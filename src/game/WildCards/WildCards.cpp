/*
 * Wild Cards of Azeroth: card-based leveling. See WildCards.h.
 *
 * Addon protocol (server -> addon, one CHAT_MSG_SYSTEM line each, kept short):
 *   WC~state~<abilityPicks>~<statPicks>~<rerolls>~<banishes>~<offerKind>~<bank>~<bankMax>
 *   WC~offer~<kind a|s>~<count>~<skipGold>
 *   WC~opt~<i>~a~<cardId>~<spellId>~<rankFrom>~<rankTo>~<rarity>~<classId>~<iconId>~<school>~<powerType>~<cost>~<name>
 *   WC~opt~<i>~s~<statId>~<rarity>~<value>~<curseStatId>~<curseValue>~<name>~<curseName>
 *   WC~offerend                 the offer above is complete; show it
 *   WC~closed                   no offer is waiting any more
 *   WC~cards~begin / WC~card~<cardId>~<spellId>~<rank>~<classId>~<iconId>~<name> / WC~cards~end
 *   WC~stats~begin / WC~stat~<statId>~<total>~<cards>~<name> / WC~stats~end
 *   WC~pw~<mana>~<maxMana>~<rage>~<maxRage>~<energy>~<maxEnergy>     (rage is x10)
 *   WC~picked~<text>            toast after a pick
 *   WC~err~<text>
 * Addon -> server: `.wc sync|open|pick <n>|reroll|banish <n>|skip`.
 */

#include "WildCards.h"
#include "Player.h"
#include "Chat.h"
#include "Database/DatabaseEnv.h"
#include "SpellMgr.h"
#include "ObjectMgr.h"
#include "World.h"
#include "Log.h"
#include "Util.h"
#include "Utilities/Random.h"
#include "Config/Config.h"
#include "ObjectAccessor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace WildCards
{

// ============================================================================
// Data
// ============================================================================

enum OfferKind : uint8
{
    OFFER_NONE    = 0,
    OFFER_ABILITY = 1,
    OFFER_STAT    = 2,
};

enum Rarity : uint8
{
    RARITY_COMMON = 0,
    RARITY_RARE,
    RARITY_EPIC,
    RARITY_LEGENDARY,
    MAX_RARITY
};

static float const RarityPercent[MAX_RARITY]    = { 3.0f, 6.0f, 10.0f, 15.0f };   // stat card size
static uint32 const RarityOdds[MAX_RARITY]      = { 60, 28, 10, 2 };               // percent chance
static float const RarityWeight[MAX_RARITY]     = { 1.0f, 0.45f, 0.17f, 0.04f };    // ability cards: rarer = dealt less

struct AbilityTemplate
{
    uint32 cardId     = 0;
    uint32 firstSpell = 0;
    uint8  classId    = 0;
    uint8  kind       = 0;
    uint8  rarity     = 0;
    uint32 minLevel   = 1;
    float  weight     = 100.0f;
    bool   classOnly  = false;
};

enum StatEffect : uint8
{
    EFFECT_UNIT_MOD_PCT,    // percent of one or more UnitMods (TOTAL_PCT)
    EFFECT_RESIST_FLAT,     // flat resistance to every magic school, scales with level
    EFFECT_CRIT,            // melee and ranged crit chance, percentage points
    EFFECT_XP,              // asked for by Player::GiveXP
    EFFECT_GOLD,            // asked for when looting money
    EFFECT_LIFESTEAL,       // asked for by Unit::DealDamage
};

struct StatTemplate
{
    uint8       id;
    char const* name;
    StatEffect  effect;
    UnitMods    mods[3];
    uint8       modCount;
    float       scale;      // card value = rarity percent x scale x level factor
    float       minTotal;
    float       maxTotal;
    bool        curse;      // may show up as a cursed card's downside
};

static StatTemplate const StatList[] =
{
    {  1, "Strength",         EFFECT_UNIT_MOD_PCT, { UNIT_MOD_STAT_STRENGTH },  1, 1.0f,  -50.0f, 300.0f, true  },
    {  2, "Agility",          EFFECT_UNIT_MOD_PCT, { UNIT_MOD_STAT_AGILITY },   1, 1.0f,  -50.0f, 300.0f, true  },
    {  3, "Stamina",          EFFECT_UNIT_MOD_PCT, { UNIT_MOD_STAT_STAMINA },   1, 1.0f,  -50.0f, 300.0f, true  },
    {  4, "Intellect",        EFFECT_UNIT_MOD_PCT, { UNIT_MOD_STAT_INTELLECT }, 1, 1.0f,  -50.0f, 300.0f, true  },
    {  5, "Spirit",           EFFECT_UNIT_MOD_PCT, { UNIT_MOD_STAT_SPIRIT },    1, 1.0f,  -50.0f, 300.0f, true  },
    { 10, "Max Health",       EFFECT_UNIT_MOD_PCT, { UNIT_MOD_HEALTH },         1, 1.0f,  -50.0f, 300.0f, true  },
    { 11, "Armor",            EFFECT_UNIT_MOD_PCT, { UNIT_MOD_ARMOR },          1, 1.5f,  -50.0f, 400.0f, true  },
    { 12, "Magic Resistance", EFFECT_RESIST_FLAT,  { UNIT_MOD_END },            0, 1.0f,    0.0f, 300.0f, false },
    { 20, "Weapon Damage",    EFFECT_UNIT_MOD_PCT, { UNIT_MOD_DAMAGE_MAINHAND, UNIT_MOD_DAMAGE_OFFHAND, UNIT_MOD_DAMAGE_RANGED }, 3, 1.0f, -50.0f, 300.0f, true },
    { 21, "Critical Strike",  EFFECT_CRIT,         { UNIT_MOD_END },            0, 0.25f, -10.0f,  40.0f, true  },
    { 30, "Mana Pool",        EFFECT_UNIT_MOD_PCT, { UNIT_MOD_MANA },           1, 2.0f,  -50.0f, 400.0f, true  },
    { 31, "Rage Pool",        EFFECT_UNIT_MOD_PCT, { UNIT_MOD_RAGE },           1, 2.0f,    0.0f, 400.0f, false },
    { 32, "Energy Pool",      EFFECT_UNIT_MOD_PCT, { UNIT_MOD_ENERGY },         1, 2.0f,    0.0f, 400.0f, false },
    { 40, "Experience Gain",  EFFECT_XP,           { UNIT_MOD_END },            0, 2.0f,    0.0f, 200.0f, false },
    { 41, "Gold Find",        EFFECT_GOLD,         { UNIT_MOD_END },            0, 3.0f,    0.0f, 300.0f, false },
    { 42, "Lifesteal",        EFFECT_LIFESTEAL,    { UNIT_MOD_END },            0, 0.25f,   0.0f,  20.0f, false },
};

static StatTemplate const* FindStat(uint32 id)
{
    for (StatTemplate const& stat : StatList)
        if (stat.id == id)
            return &stat;
    return nullptr;
}

struct Settings
{
    bool   enabled         = true;
    bool   friendlyFactions = true;
    uint32 cardsPerOffer   = 4;
    uint32 statInterval    = 5;
    float  ownClassWeight  = 3.0f;
    float  rankUpWeight    = 2.0f;
    uint32 rerollsAtStart  = 2;
    uint32 rerollEvery     = 5;
    uint32 banishesAtStart = 1;
    uint32 banishEvery     = 10;
    uint32 curseChance     = 10;
};

static Settings sSettings;
static std::vector<AbilityTemplate> sAbilities;
static std::unordered_map<uint32, size_t> sAbilityByCard;    // card id -> index
static std::unordered_map<uint32, uint32> sCardBySpell;      // any rank -> card id

struct OwnedAbility
{
    uint32 spellId = 0;
    uint8  picks   = 0;
};

struct Option
{
    uint8  kind       = OFFER_NONE;
    uint32 id         = 0;      // card id or stat id
    uint32 spellId    = 0;      // ability: the rank the card teaches
    uint8  rarity     = 0;
    float  value      = 0.0f;   // stat: percent
    uint8  curseStat  = 0;
    float  curseValue = 0.0f;
};

struct PlayerCards
{
    std::map<uint32, OwnedAbility> abilities;   // by card id
    std::map<uint8, float> stats;               // stat id -> total
    std::map<uint8, uint16> statCards;          // stat id -> cards picked
    std::set<uint32> banished;
    uint32 abilityPicks = 0;
    uint32 statPicks    = 0;
    uint32 rerolls      = 0;
    uint32 banishes     = 0;
    uint32 xpBank       = 0;
    uint32 bonusPicks   = 0;
    uint8  offerKind    = OFFER_NONE;
    std::vector<Option> offer;

    std::map<uint8, float> applied;             // what is applied to the unit right now
    bool   loaded       = false;
    uint32 powerTimer   = 0;
    uint32 sentPower[6] = {};
    bool   powerSent    = false;
};

// ============================================================================
// Helpers
// ============================================================================

static PlayerCards* Cards(Player const* player)
{
    return player ? player->GetWildCards() : nullptr;
}

// ============================================================================
// Friendly factions
// ============================================================================
// Friends play together whatever their faction, so the other side's cities
// must not attack them. Forced reactions are checked in both directions
// (WorldObject::GetReactionTo): the player sees these factions as friendly,
// and their guards, vendors, bankers and innkeepers treat the player as a
// friend. Quest targets the other side is sent to kill were moved to their
// side's "generic" faction (migration 20261129200003), which is not forced,
// so those quests still work.

static uint32 const AllianceCityFactions[] =
{
    72,     // Stormwind
    47,     // Ironforge
    69,     // Darnassus
    54,     // Gnomeregan Exiles
    890,    // Silverwing Sentinels
    730,    // Stormpike Guard
    509,    // The League of Arathor
};

static uint32 const HordeCityFactions[] =
{
    76,     // Orgrimmar
    68,     // Undercity
    81,     // Thunder Bluff
    530,    // Darkspear Trolls
    889,    // Warsong Outriders
    729,    // Frostwolf Clan
    510,    // The Defilers
};

static void ApplyFriendlyFactions(Player* player)
{
    if (!sSettings.friendlyFactions)
        return;
    bool alliance = player->GetTeam() == ALLIANCE;
    if (alliance)
        for (uint32 faction : HordeCityFactions)
            player->GetReputationMgr().ApplyForceReaction(faction, REP_FRIENDLY, true);
    else
        for (uint32 faction : AllianceCityFactions)
            player->GetReputationMgr().ApplyForceReaction(faction, REP_FRIENDLY, true);
    player->GetReputationMgr().SendForceReactions();
}

static std::string Clean(std::string text)
{
    for (char& c : text)
        if (c == '~' || c == '|' || c == '\n' || c == '\r')
            c = ' ';
    return text;
}

static void Send(Player* player, std::string const& line)
{
    if (player && player->GetSession())
        ChatHandler(player).SendSysMessage(line.c_str());
}

static std::string Num(float value)
{
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "%.1f", value);
    return buffer;
}

static SpellEntry const* Spell(uint32 spellId)
{
    return sSpellMgr.GetSpellEntry(spellId);
}

static uint32 SpellLevelOf(uint32 spellId)
{
    SpellEntry const* entry = Spell(spellId);
    return entry ? std::max<uint32>(entry->spellLevel, 1) : 255;
}

static uint32 NextRank(uint32 spellId)
{
    SpellChainMapNext const& next = sSpellMgr.GetSpellChainNext();
    for (auto itr = next.lower_bound(spellId); itr != next.upper_bound(spellId); ++itr)
        if (SpellChainNode const* node = sSpellMgr.GetSpellChainNode(itr->second))
            if (node->prev == spellId)
                return itr->second;
    return 0;
}

static uint32 RankOf(uint32 spellId)
{
    uint8 rank = sSpellMgr.GetSpellRank(spellId);
    return rank ? rank : 1;
}

// The highest rank the level allows (0 if not even the first).
static uint32 BestRankFor(uint32 firstSpell, uint32 level)
{
    uint32 best = SpellLevelOf(firstSpell) <= level ? firstSpell : 0;
    uint32 guard = 0;
    for (uint32 spell = NextRank(firstSpell); spell && guard < 32; spell = NextRank(spell), ++guard)
    {
        if (SpellLevelOf(spell) <= level)
            best = spell;
        else
            break;
    }
    return best;
}

// The highest rank of the chain the player knows (0 if none).
static uint32 KnownRank(Player const* player, uint32 firstSpell)
{
    uint32 known = 0;
    uint32 guard = 0;
    for (uint32 spell = firstSpell; spell && guard < 32; spell = NextRank(spell), ++guard)
        if (player->HasSpell(spell))
            known = spell;
    return known;
}

static AbilityTemplate const* FindAbility(uint32 cardOrSpellId)
{
    auto byCard = sAbilityByCard.find(cardOrSpellId);
    if (byCard != sAbilityByCard.end())
        return &sAbilities[byCard->second];
    auto bySpell = sCardBySpell.find(cardOrSpellId);
    if (bySpell != sCardBySpell.end())
        return &sAbilities[sAbilityByCard[bySpell->second]];
    return nullptr;
}

// For host commands: a number is first read as a spell id (what spell links
// and .lookup give), then as a card id.
static AbilityTemplate const* FindAbilityForCommand(uint32 spellOrCardId)
{
    auto bySpell = sCardBySpell.find(spellOrCardId);
    if (bySpell != sCardBySpell.end())
        return &sAbilities[sAbilityByCard[bySpell->second]];
    return FindAbility(spellOrCardId);
}

static uint8 RollRarity()
{
    uint32 roll = urand(1, 100);
    uint32 sum = 0;
    for (uint8 rarity = 0; rarity < MAX_RARITY; ++rarity)
    {
        sum += RarityOdds[rarity];
        if (roll <= sum)
            return rarity;
    }
    return RARITY_COMMON;
}

static float LevelFactor(uint32 level)
{
    return 1.0f + float(level) / 60.0f;
}

static float Round1(float value)
{
    return std::round(value * 10.0f) / 10.0f;
}

static uint32 SkipGold(Player const* player)
{
    uint32 level = player->GetLevel();
    return std::max<uint32>(level * level * 10, 10);
}

static float StatTotal(PlayerCards const* cards, uint8 statId)
{
    if (!cards)
        return 0.0f;
    auto itr = cards->stats.find(statId);
    return itr == cards->stats.end() ? 0.0f : itr->second;
}

// ============================================================================
// Stat cards on the unit
// ============================================================================

static float AppliedAmount(Player const* player, StatTemplate const& stat, float total)
{
    switch (stat.effect)
    {
        case EFFECT_UNIT_MOD_PCT:
        case EFFECT_CRIT:
            return total;
        case EFFECT_RESIST_FLAT:
            return std::floor(total * float(player->GetLevel()) / 10.0f);
        default:
            return 0.0f;    // read on demand, nothing to apply
    }
}

static void ApplyAmount(Player* player, StatTemplate const& stat, float amount, bool apply)
{
    if (amount == 0.0f)
        return;
    switch (stat.effect)
    {
        case EFFECT_UNIT_MOD_PCT:
            for (uint8 i = 0; i < stat.modCount; ++i)
                player->HandleStatModifier(stat.mods[i], TOTAL_PCT, amount, apply);
            break;
        case EFFECT_RESIST_FLAT:
            for (uint32 mod = UNIT_MOD_RESISTANCE_HOLY; mod <= UNIT_MOD_RESISTANCE_ARCANE; ++mod)
                player->HandleStatModifier(UnitMods(mod), TOTAL_VALUE, amount, apply);
            break;
        case EFFECT_CRIT:
            player->HandleBaseModValue(CRIT_PERCENTAGE, FLAT_MOD, amount, apply);
            player->HandleBaseModValue(RANGED_CRIT_PERCENTAGE, FLAT_MOD, amount, apply);
            break;
        default:
            break;
    }
}

// Bring the unit's modifiers in line with the card totals.
static void ApplyStats(Player* player, PlayerCards& cards)
{
    for (StatTemplate const& stat : StatList)
    {
        float wanted = AppliedAmount(player, stat, StatTotal(&cards, stat.id));
        float& current = cards.applied[stat.id];
        if (wanted == current)
            continue;
        ApplyAmount(player, stat, current, false);
        ApplyAmount(player, stat, wanted, true);
        current = wanted;
    }
}

static void AddStatTotal(PlayerCards& cards, uint8 statId, float value)
{
    StatTemplate const* stat = FindStat(statId);
    if (!stat)
        return;
    float total = StatTotal(&cards, statId) + value;
    cards.stats[statId] = Round1(std::max(stat->minTotal, std::min(stat->maxTotal, total)));
}

// ============================================================================
// Messages
// ============================================================================

static void SendState(Player* player, PlayerCards const& cards)
{
    uint32 bankMax = player->GetLevel() >= sWorld.getConfig(CONFIG_UINT32_MAX_PLAYER_LEVEL)
        ? std::max<uint32>(sObjectMgr.GetXPForLevel(player->GetLevel() - 1), 1) : 0;
    std::ostringstream line;
    line << "WC~state~" << cards.abilityPicks << "~" << cards.statPicks << "~" << cards.rerolls << "~"
         << cards.banishes << "~" << uint32(cards.offerKind) << "~" << cards.xpBank << "~" << bankMax;
    Send(player, line.str());
}

static std::string OptionLine(Player const* player, uint32 index, Option const& option)
{
    std::ostringstream line;
    line << "WC~opt~" << index << "~";
    if (option.kind == OFFER_ABILITY)
    {
        AbilityTemplate const* ability = FindAbility(option.id);
        SpellEntry const* spell = Spell(option.spellId);
        uint32 known = ability ? KnownRank(player, ability->firstSpell) : 0;
        line << "a~" << option.id << "~" << option.spellId << "~" << (known ? RankOf(known) : 0) << "~"
             << RankOf(option.spellId) << "~" << uint32(option.rarity) << "~" << uint32(ability ? ability->classId : 0) << "~"
             << (spell ? spell->SpellIconID : 0) << "~" << (spell ? spell->School : 0) << "~"
             << (spell ? spell->powerType : 0) << "~" << (spell ? spell->manaCost : 0) << "~"
             << Clean(spell ? spell->SpellName[0] : "Unknown");
    }
    else
    {
        StatTemplate const* stat = FindStat(option.id);
        StatTemplate const* curse = option.curseStat ? FindStat(option.curseStat) : nullptr;
        line << "s~" << option.id << "~" << uint32(option.rarity) << "~" << Num(option.value) << "~"
             << uint32(option.curseStat) << "~" << Num(option.curseValue) << "~"
             << (stat ? stat->name : "?") << "~" << (curse ? curse->name : "");
    }
    return line.str();
}

static void SendOffer(Player* player, PlayerCards const& cards)
{
    if (cards.offerKind == OFFER_NONE || cards.offer.empty())
    {
        Send(player, "WC~closed");
        return;
    }
    std::ostringstream head;
    head << "WC~offer~" << (cards.offerKind == OFFER_ABILITY ? "a" : "s") << "~" << cards.offer.size() << "~" << SkipGold(player);
    Send(player, head.str());
    for (uint32 i = 0; i < cards.offer.size(); ++i)
        Send(player, OptionLine(player, i + 1, cards.offer[i]));
    Send(player, "WC~offerend");
}

static void SendCards(Player* player, PlayerCards const& cards)
{
    Send(player, "WC~cards~begin");
    for (auto const& itr : cards.abilities)
    {
        SpellEntry const* spell = Spell(itr.second.spellId);
        AbilityTemplate const* ability = FindAbility(itr.first);
        std::ostringstream line;
        line << "WC~card~" << itr.first << "~" << itr.second.spellId << "~" << RankOf(itr.second.spellId) << "~"
             << uint32(ability ? ability->classId : 0) << "~" << (spell ? spell->SpellIconID : 0) << "~"
             << Clean(spell ? spell->SpellName[0] : "Unknown");
        Send(player, line.str());
    }
    Send(player, "WC~cards~end");
}

static void SendStats(Player* player, PlayerCards const& cards)
{
    Send(player, "WC~stats~begin");
    for (auto const& itr : cards.stats)
    {
        StatTemplate const* stat = FindStat(itr.first);
        if (!stat || itr.second == 0.0f)
            continue;
        auto count = cards.statCards.find(itr.first);
        std::ostringstream line;
        line << "WC~stat~" << uint32(itr.first) << "~" << Num(itr.second) << "~"
             << (count == cards.statCards.end() ? 0 : count->second) << "~" << stat->name;
        Send(player, line.str());
    }
    Send(player, "WC~stats~end");
}

// ============================================================================
// Dealing
// ============================================================================

struct Candidate
{
    uint32 cardId;
    uint32 spellId;
    float  weight;
};

static int PickWeighted(std::vector<Candidate> const& candidates, std::vector<bool> const& taken)
{
    double total = 0.0;
    for (size_t i = 0; i < candidates.size(); ++i)
        if (!taken[i])
            total += candidates[i].weight;
    if (total <= 0.0)
        return -1;
    double roll = double(frand(0.0f, 1.0f)) * total;
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        if (taken[i])
            continue;
        roll -= candidates[i].weight;
        if (roll <= 0.0)
            return int(i);
    }
    for (size_t i = candidates.size(); i-- > 0;)
        if (!taken[i])
            return int(i);
    return -1;
}

// Cards the player could be dealt now, split into new abilities and rank-ups.
static void AbilityCandidates(Player const* player, PlayerCards const& cards, std::set<uint32> const& exclude,
                              std::vector<Candidate>& fresh, std::vector<Candidate>& rankUps)
{
    uint32 level = player->GetLevel();
    uint8 playerClass = player->GetClass();
    for (AbilityTemplate const& ability : sAbilities)
    {
        if (exclude.count(ability.cardId) || cards.banished.count(ability.cardId))
            continue;
        if (ability.classOnly && ability.classId != playerClass)
            continue;
        if (ability.minLevel > level)
            continue;
        uint32 best = BestRankFor(ability.firstSpell, level);
        if (!best)
            continue;
        uint32 known = KnownRank(player, ability.firstSpell);
        if (known)
        {
            if (SpellLevelOf(known) >= SpellLevelOf(best))
                continue;   // nothing better yet
            rankUps.push_back({ ability.cardId, best, ability.weight * sSettings.rankUpWeight });
        }
        else
        {
            float weight = ability.weight * RarityWeight[std::min<uint8>(ability.rarity, MAX_RARITY - 1)];
            if (ability.classId == playerClass)
                weight *= sSettings.ownClassWeight;
            fresh.push_back({ ability.cardId, best, weight });
        }
    }
}

static Option AbilityOption(Candidate const& candidate)
{
    Option option;
    option.kind = OFFER_ABILITY;
    option.id = candidate.cardId;
    option.spellId = candidate.spellId;
    if (AbilityTemplate const* ability = FindAbility(candidate.cardId))
        option.rarity = ability->rarity;
    return option;
}

static bool DealAbilityOffer(Player const* player, PlayerCards& cards)
{
    std::vector<Candidate> fresh, rankUps;
    AbilityCandidates(player, cards, {}, fresh, rankUps);

    cards.offer.clear();
    uint32 count = std::max<uint32>(1, sSettings.cardsPerOffer);

    // One slot goes to a rank-up when one is possible, so known abilities
    // keep up with the player's level.
    if (!rankUps.empty() && count >= 2)
    {
        std::vector<bool> taken(rankUps.size(), false);
        int index = PickWeighted(rankUps, taken);
        if (index >= 0)
        {
            cards.offer.push_back(AbilityOption(rankUps[index]));
            rankUps.erase(rankUps.begin() + index);
        }
    }

    std::vector<Candidate> pool = fresh;
    pool.insert(pool.end(), rankUps.begin(), rankUps.end());
    std::vector<bool> taken(pool.size(), false);
    while (cards.offer.size() < count)
    {
        int index = PickWeighted(pool, taken);
        if (index < 0)
            break;
        taken[index] = true;
        cards.offer.push_back(AbilityOption(pool[index]));
    }

    cards.offerKind = cards.offer.empty() ? OFFER_NONE : OFFER_ABILITY;
    return !cards.offer.empty();
}

static Option StatOption(uint32 level, std::set<uint8>& used)
{
    std::vector<StatTemplate const*> choices;
    for (StatTemplate const& stat : StatList)
        if (!used.count(stat.id))
            choices.push_back(&stat);
    StatTemplate const* stat = choices.empty() ? &StatList[0] : choices[urand(0, choices.size() - 1)];
    used.insert(stat->id);

    Option option;
    option.kind = OFFER_STAT;
    option.id = stat->id;
    option.rarity = RollRarity();
    option.value = Round1(RarityPercent[option.rarity] * stat->scale * LevelFactor(level));

    // Cursed: a bigger upside, paid for with another stat.
    if (urand(1, 100) <= sSettings.curseChance)
    {
        std::vector<StatTemplate const*> downsides;
        for (StatTemplate const& other : StatList)
            if (other.curse && other.id != stat->id)
                downsides.push_back(&other);
        if (!downsides.empty())
        {
            StatTemplate const* curse = downsides[urand(0, downsides.size() - 1)];
            option.value = Round1(option.value * 1.75f);
            option.curseStat = curse->id;
            option.curseValue = -Round1(RarityPercent[option.rarity] * curse->scale * LevelFactor(level) * 0.6f);
        }
    }
    return option;
}

static bool DealStatOffer(Player const* player, PlayerCards& cards)
{
    cards.offer.clear();
    std::set<uint8> used;
    uint32 count = std::max<uint32>(1, sSettings.cardsPerOffer);
    for (uint32 i = 0; i < count; ++i)
        cards.offer.push_back(StatOption(player->GetLevel(), used));
    cards.offerKind = OFFER_STAT;
    return true;
}

// Deal the next waiting offer: abilities first, then stats.
static void DealNext(Player* player, PlayerCards& cards)
{
    if (cards.offerKind != OFFER_NONE)
        return;
    while (cards.abilityPicks > 0)
    {
        if (DealAbilityOffer(player, cards))
            return;
        // Nothing left to learn at this level: turn the pick into a stat pick.
        --cards.abilityPicks;
        ++cards.statPicks;
        Send(player, "WC~picked~No new abilities to learn right now: you get a stat card instead.");
    }
    if (cards.statPicks > 0)
        DealStatOffer(player, cards);
}

static void FinishPick(Player* player, PlayerCards& cards, uint8 kind)
{
    if (kind == OFFER_ABILITY && cards.abilityPicks > 0)
        --cards.abilityPicks;
    else if (kind == OFFER_STAT && cards.statPicks > 0)
        --cards.statPicks;
    cards.offer.clear();
    cards.offerKind = OFFER_NONE;
    DealNext(player, cards);
    SendOffer(player, cards);
    SendState(player, cards);
}

static void LearnAbility(Player* player, PlayerCards& cards, uint32 cardId, uint32 spellId)
{
    if (!player->HasSpell(spellId))
        player->LearnSpell(spellId, false);
    OwnedAbility& owned = cards.abilities[cardId];
    owned.spellId = spellId;
    owned.picks = std::min<uint32>(owned.picks + 1, 255);
}

// ============================================================================
// Loading and saving
// ============================================================================

static std::string SerializeOffer(PlayerCards const& cards)
{
    std::ostringstream out;
    for (Option const& option : cards.offer)
    {
        if (option.kind == OFFER_ABILITY)
            out << "a:" << option.id << ":" << option.spellId << ":" << uint32(option.rarity) << ";";
        else
            out << "s:" << option.id << ":" << uint32(option.rarity) << ":" << Num(option.value) << ":"
                << uint32(option.curseStat) << ":" << Num(option.curseValue) << ";";
    }
    return out.str();
}

static void ParseOffer(PlayerCards& cards, std::string const& text)
{
    cards.offer.clear();
    std::stringstream entries(text);
    std::string entry;
    while (std::getline(entries, entry, ';'))
    {
        std::vector<std::string> f;
        std::stringstream fields(entry);
        std::string field;
        while (std::getline(fields, field, ':'))
            f.push_back(field);
        Option option;
        if (f.size() >= 4 && f[0] == "a")
        {
            option.kind = OFFER_ABILITY;
            option.id = strtoul(f[1].c_str(), nullptr, 10);
            option.spellId = strtoul(f[2].c_str(), nullptr, 10);
            option.rarity = uint8(strtoul(f[3].c_str(), nullptr, 10));
            if (!FindAbility(option.id) || !Spell(option.spellId))
                continue;
        }
        else if (f.size() >= 6 && f[0] == "s")
        {
            option.kind = OFFER_STAT;
            option.id = strtoul(f[1].c_str(), nullptr, 10);
            option.rarity = uint8(std::min<unsigned long>(strtoul(f[2].c_str(), nullptr, 10), MAX_RARITY - 1));
            option.value = float(atof(f[3].c_str()));
            option.curseStat = uint8(strtoul(f[4].c_str(), nullptr, 10));
            option.curseValue = float(atof(f[5].c_str()));
            if (!FindStat(option.id))
                continue;
        }
        else
            continue;
        cards.offer.push_back(option);
    }
}

void LoadFromDB()
{
    sSettings.enabled         = sConfig.GetBoolDefault("WildCards.Enable", true);
    sSettings.friendlyFactions = sConfig.GetBoolDefault("WildCards.FriendlyFactions", true);
    sSettings.cardsPerOffer   = std::min<uint32>(std::max<int32>(sConfig.GetIntDefault("WildCards.CardsPerOffer", 4), 3), 6);
    sSettings.statInterval    = std::max<int32>(sConfig.GetIntDefault("WildCards.StatInterval", 5), 1);
    sSettings.ownClassWeight  = std::max(sConfig.GetFloatDefault("WildCards.OwnClassWeight", 3.0f), 0.0f);
    sSettings.rankUpWeight    = std::max(sConfig.GetFloatDefault("WildCards.RankUpWeight", 2.0f), 0.0f);
    sSettings.rerollsAtStart  = std::max<int32>(sConfig.GetIntDefault("WildCards.RerollsAtStart", 2), 0);
    sSettings.rerollEvery     = std::max<int32>(sConfig.GetIntDefault("WildCards.RerollEvery", 5), 1);
    sSettings.banishesAtStart = std::max<int32>(sConfig.GetIntDefault("WildCards.BanishesAtStart", 1), 0);
    sSettings.banishEvery     = std::max<int32>(sConfig.GetIntDefault("WildCards.BanishEvery", 10), 1);
    sSettings.curseChance     = std::min<uint32>(std::max<int32>(sConfig.GetIntDefault("WildCards.CurseChance", 10), 0), 100);

    sAbilities.clear();
    sAbilityByCard.clear();
    sCardBySpell.clear();

    std::unique_ptr<QueryResult> result = WorldDatabase.Query(
        "SELECT `card_id`, `spell_id`, `class_id`, `kind`, `rarity`, `weight`, `class_only` "
        "FROM `wildcards_ability` WHERE `enabled` = 1 ORDER BY `card_id`");
    if (!result)
    {
        sLog.Out(LOG_BASIC, LOG_LVL_ERROR, "Wild Cards: no ability cards in `wildcards_ability`; offers will only deal stat cards.");
        return;
    }

    uint32 skipped = 0;
    do
    {
        Field* fields = result->Fetch();
        AbilityTemplate ability;
        ability.cardId = fields[0].GetUInt32();
        // Rank 1 of many spells is a starting spell no trainer teaches, so the
        // pool may name a later rank: walk back to the real first rank.
        ability.firstSpell = sSpellMgr.GetFirstSpellInChain(fields[1].GetUInt32());
        ability.classId = fields[2].GetUInt8();
        ability.kind = fields[3].GetUInt8();
        ability.rarity = std::min<uint8>(fields[4].GetUInt8(), MAX_RARITY - 1);
        ability.weight = float(fields[5].GetUInt32());
        ability.classOnly = fields[6].GetUInt8() != 0;

        if (!Spell(ability.firstSpell) || sCardBySpell.count(ability.firstSpell))
        {
            ++skipped;
            continue;
        }
        ability.minLevel = SpellLevelOf(ability.firstSpell);

        sAbilityByCard[ability.cardId] = sAbilities.size();
        uint32 guard = 0;
        for (uint32 spell = ability.firstSpell; spell && guard < 32; spell = NextRank(spell), ++guard)
            sCardBySpell[spell] = ability.cardId;
        sAbilities.push_back(ability);
    } while (result->NextRow());

    // The host's own settings for this world override the config file.
    if (std::unique_ptr<QueryResult> saved = CharacterDatabase.Query("SELECT `name`, `value` FROM `wildcards_settings`"))
    {
        do
        {
            Field* f = saved->Fetch();
            std::string result;
            SetSetting(f[0].GetCppString(), f[1].GetCppString(), result);
        } while (saved->NextRow());
    }

    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL, ">> Wild Cards: %u ability cards loaded (%u skipped), %u stat cards, %u cards per offer, stat offer every %u levels.",
        uint32(sAbilities.size()), skipped, uint32(sizeof(StatList) / sizeof(StatList[0])), sSettings.cardsPerOffer, sSettings.statInterval);
}

void OnLogin(Player* player)
{
    if (!sSettings.enabled || !player)
        return;
    if (Cards(player))
    {
        // Logged back in to a character still in the world: the cards are
        // loaded, but the client starts over.
        ApplyFriendlyFactions(player);
        Sync(player);
        return;
    }

    PlayerCards* cards = new PlayerCards();
    player->SetWildCards(cards);
    uint32 guid = player->GetGUIDLow();
    uint32 level = player->GetLevel();

    if (std::unique_ptr<QueryResult> state = CharacterDatabase.PQuery(
            "SELECT `ability_picks`, `stat_picks`, `rerolls`, `banishes`, `xp_bank`, `bonus_picks`, `offer_kind`, `offer` "
            "FROM `character_wildcards_state` WHERE `guid` = %u", guid))
    {
        Field* f = state->Fetch();
        cards->abilityPicks = f[0].GetUInt32();
        cards->statPicks = f[1].GetUInt32();
        cards->rerolls = f[2].GetUInt32();
        cards->banishes = f[3].GetUInt32();
        cards->xpBank = f[4].GetUInt32();
        cards->bonusPicks = f[5].GetUInt32();
        cards->offerKind = f[6].GetUInt8();
        ParseOffer(*cards, f[7].GetCppString());
        if (cards->offer.empty())
            cards->offerKind = OFFER_NONE;
    }
    else
    {
        // A character made before Wild Cards (or a fresh level 1): every
        // level it already has is a pick waiting.
        cards->abilityPicks = level > 1 ? level - 1 : 0;
        cards->statPicks = level / sSettings.statInterval;
        cards->rerolls = sSettings.rerollsAtStart + level / sSettings.rerollEvery;
        cards->banishes = sSettings.banishesAtStart + level / sSettings.banishEvery;
    }

    if (std::unique_ptr<QueryResult> owned = CharacterDatabase.PQuery(
            "SELECT `card_id`, `spell_id`, `picks` FROM `character_wildcards` WHERE `guid` = %u", guid))
    {
        do
        {
            Field* f = owned->Fetch();
            if (!FindAbility(f[0].GetUInt32()) || !Spell(f[1].GetUInt32()))
                continue;
            OwnedAbility& ability = cards->abilities[f[0].GetUInt32()];
            ability.spellId = f[1].GetUInt32();
            ability.picks = f[2].GetUInt8();
        } while (owned->NextRow());
    }

    if (std::unique_ptr<QueryResult> stats = CharacterDatabase.PQuery(
            "SELECT `stat_id`, `total`, `cards` FROM `character_wildcards_stats` WHERE `guid` = %u", guid))
    {
        do
        {
            Field* f = stats->Fetch();
            if (!FindStat(f[0].GetUInt8()))
                continue;
            cards->stats[f[0].GetUInt8()] = f[1].GetFloat();
            cards->statCards[f[0].GetUInt8()] = f[2].GetUInt16();
        } while (stats->NextRow());
    }

    if (std::unique_ptr<QueryResult> banished = CharacterDatabase.PQuery(
            "SELECT `card_id` FROM `character_wildcards_banished` WHERE `guid` = %u", guid))
    {
        do
            cards->banished.insert(banished->Fetch()[0].GetUInt32());
        while (banished->NextRow());
    }

    cards->loaded = true;

    ApplyFriendlyFactions(player);

    // The spells are the character's own; relearn any the spell book lost.
    for (auto const& itr : cards->abilities)
        if (!player->HasSpell(itr.second.spellId))
            player->LearnSpell(itr.second.spellId, false);

    // The saved health and mana were capped to the maximum without the stat
    // cards; someone who logged out full should come back full with them.
    bool fullHealth = player->GetHealth() >= player->GetMaxHealth();
    bool fullMana = player->GetPower(POWER_MANA) >= player->GetMaxPower(POWER_MANA);
    ApplyStats(player, *cards);
    if (fullHealth && player->IsAlive())
        player->SetHealth(player->GetMaxHealth());
    if (fullMana)
        player->SetPower(POWER_MANA, player->GetMaxPower(POWER_MANA));
    DealNext(player, *cards);
    Sync(player);
    // Everyone else learns whether a host or co-host just arrived.
    if (RoleOf(player))
        SendStaff(nullptr);
}

void OnSave(Player* player)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;

    uint32 guid = player->GetGUIDLow();

    CharacterDatabase.PExecute("DELETE FROM `character_wildcards` WHERE `guid` = %u", guid);
    if (!cards->abilities.empty())
    {
        std::ostringstream sql;
        sql << "INSERT INTO `character_wildcards` (`guid`, `card_id`, `spell_id`, `picks`) VALUES ";
        bool first = true;
        for (auto const& itr : cards->abilities)
        {
            sql << (first ? "" : ",") << "(" << guid << "," << itr.first << "," << itr.second.spellId << "," << uint32(itr.second.picks) << ")";
            first = false;
        }
        CharacterDatabase.Execute(sql.str().c_str());
    }

    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_stats` WHERE `guid` = %u", guid);
    if (!cards->stats.empty())
    {
        std::ostringstream sql;
        sql << "INSERT INTO `character_wildcards_stats` (`guid`, `stat_id`, `total`, `cards`) VALUES ";
        bool first = true;
        for (auto const& itr : cards->stats)
        {
            auto count = cards->statCards.find(itr.first);
            sql << (first ? "" : ",") << "(" << guid << "," << uint32(itr.first) << "," << Num(itr.second) << ","
                << (count == cards->statCards.end() ? 0 : count->second) << ")";
            first = false;
        }
        CharacterDatabase.Execute(sql.str().c_str());
    }

    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_banished` WHERE `guid` = %u", guid);
    if (!cards->banished.empty())
    {
        std::ostringstream sql;
        sql << "INSERT INTO `character_wildcards_banished` (`guid`, `card_id`) VALUES ";
        bool first = true;
        for (uint32 cardId : cards->banished)
        {
            sql << (first ? "" : ",") << "(" << guid << "," << cardId << ")";
            first = false;
        }
        CharacterDatabase.Execute(sql.str().c_str());
    }

    CharacterDatabase.PExecute(
        "REPLACE INTO `character_wildcards_state` (`guid`, `ability_picks`, `stat_picks`, `rerolls`, `banishes`, `xp_bank`, `bonus_picks`, `offer_kind`, `offer`) "
        "VALUES (%u, %u, %u, %u, %u, %u, %u, %u, '%s')",
        guid, cards->abilityPicks, cards->statPicks, cards->rerolls, cards->banishes, cards->xpBank, cards->bonusPicks,
        uint32(cards->offerKind), SerializeOffer(*cards).c_str());
}

void DeleteCharacter(uint32 lowGuid)
{
    CharacterDatabase.PExecute("DELETE FROM `character_wildcards` WHERE `guid` = %u", lowGuid);
    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_stats` WHERE `guid` = %u", lowGuid);
    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_banished` WHERE `guid` = %u", lowGuid);
    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_state` WHERE `guid` = %u", lowGuid);
}

void OnDestroy(Player* player)
{
    delete Cards(player);
    player->SetWildCards(nullptr);
}

// ============================================================================
// Hooks
// ============================================================================

void OnLevelChanged(Player* player, uint32 oldLevel)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;

    uint32 newLevel = player->GetLevel();
    for (uint32 level = oldLevel + 1; level <= newLevel; ++level)
    {
        ++cards->abilityPicks;
        if (level % sSettings.statInterval == 0)
            ++cards->statPicks;
        if (level % sSettings.rerollEvery == 0)
            ++cards->rerolls;
        if (level % sSettings.banishEvery == 0)
            ++cards->banishes;
    }

    ApplyStats(player, *cards);     // level-scaled stats (magic resistance)
    if (cards->offerKind == OFFER_NONE)
    {
        DealNext(player, *cards);
        SendOffer(player, *cards);
    }
    SendState(player, *cards);
}

void OnXpAtLevelCap(Player* player, uint32 xp)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded || !xp)
        return;

    uint32 bar = std::max<uint32>(sObjectMgr.GetXPForLevel(player->GetLevel() - 1), 1000);
    cards->xpBank += xp;
    bool earned = false;
    while (cards->xpBank >= bar)
    {
        cards->xpBank -= bar;
        ++cards->bonusPicks;
        // Bonus picks alternate between ability and stat cards.
        if (cards->bonusPicks % 2)
            ++cards->abilityPicks;
        else
            ++cards->statPicks;
        earned = true;
    }

    if (earned && cards->offerKind == OFFER_NONE)
    {
        Send(player, "WC~picked~Your experience bar filled: a bonus card pick!");
        DealNext(player, *cards);
        SendOffer(player, *cards);
    }
    SendState(player, *cards);
}

void OnUpdate(Player* player, uint32 diff)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;

    if (cards->powerTimer > diff)
    {
        cards->powerTimer -= diff;
        return;
    }
    cards->powerTimer = 250;

    // The game only shows a class's own power bar; the addon draws all three.
    uint32 power[6] =
    {
        player->GetPower(POWER_MANA),   player->GetMaxPower(POWER_MANA),
        player->GetPower(POWER_RAGE),   player->GetMaxPower(POWER_RAGE),
        player->GetPower(POWER_ENERGY), player->GetMaxPower(POWER_ENERGY),
    };
    if (cards->powerSent && memcmp(power, cards->sentPower, sizeof(power)) == 0)
        return;
    memcpy(cards->sentPower, power, sizeof(power));
    cards->powerSent = true;

    std::ostringstream line;
    line << "WC~pw~" << power[0] << "~" << power[1] << "~" << power[2] << "~" << power[3] << "~" << power[4] << "~" << power[5];
    Send(player, line.str());
}

bool HasAllPowers(Unit const* unit)
{
    return sSettings.enabled && unit && unit->IsPlayer();
}

bool FriendlyFactions()
{
    return sSettings.friendlyFactions;
}

float XpMultiplier(Player const* player)
{
    return 1.0f + StatTotal(Cards(player), 40) / 100.0f;
}

float GoldMultiplier(Player const* player)
{
    return 1.0f + StatTotal(Cards(player), 41) / 100.0f;
}

float LifestealFraction(Player const* player)
{
    return std::max(0.0f, std::min(StatTotal(Cards(player), 42), 20.0f)) / 100.0f;
}

// ============================================================================
// Player actions
// ============================================================================

void Sync(Player* player)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;
    // Who this player is in this world: the GM menu shows for the host and co-hosts.
    char const* role = RoleOf(player);
    Send(player, "WC~me~" + std::to_string(uint32(player->GetSession()->GetSecurity())) + "~" + (role ? role : ""));
    SendStaff(player);
    SendCards(player, *cards);
    SendStats(player, *cards);
    SendState(player, *cards);
    SendOffer(player, *cards);
    cards->powerSent = false;   // resend the bars too
}

void Open(Player* player)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;
    DealNext(player, *cards);
    SendOffer(player, *cards);
    SendState(player, *cards);
}

bool Pick(Player* player, uint32 index, std::string& error)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded || cards->offer.empty())
    {
        error = "There is no card offer waiting.";
        return false;
    }
    if (index < 1 || index > cards->offer.size())
    {
        error = "There is no card with that number.";
        return false;
    }

    Option const option = cards->offer[index - 1];
    uint8 kind = cards->offerKind;
    if (option.kind == OFFER_ABILITY)
    {
        AbilityTemplate const* ability = FindAbility(option.id);
        SpellEntry const* spell = Spell(option.spellId);
        if (!ability || !spell)
        {
            error = "That card no longer exists.";
            return false;
        }
        bool rankUp = KnownRank(player, ability->firstSpell) != 0;
        LearnAbility(player, *cards, option.id, option.spellId);
        std::ostringstream text;
        text << "WC~picked~" << (rankUp ? "Ranked up " : "Learned ") << Clean(spell->SpellName[0])
             << " (Rank " << RankOf(option.spellId) << ")";
        Send(player, text.str());
        SendCards(player, *cards);
    }
    else
    {
        StatTemplate const* stat = FindStat(option.id);
        if (!stat)
        {
            error = "That card no longer exists.";
            return false;
        }
        AddStatTotal(*cards, option.id, option.value);
        ++cards->statCards[option.id];
        std::ostringstream text;
        text << "WC~picked~+" << Num(option.value) << "% " << stat->name;
        if (StatTemplate const* curse = option.curseStat ? FindStat(option.curseStat) : nullptr)
        {
            AddStatTotal(*cards, option.curseStat, option.curseValue);
            text << ", " << Num(option.curseValue) << "% " << curse->name;
        }
        ApplyStats(player, *cards);
        Send(player, text.str());
        SendStats(player, *cards);
    }

    FinishPick(player, *cards, kind);
    return true;
}

bool Reroll(Player* player, std::string& error)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded || cards->offer.empty())
    {
        error = "There is no card offer to reroll.";
        return false;
    }
    if (cards->rerolls == 0)
    {
        error = "You have no rerolls left. You earn one every few levels.";
        return false;
    }
    --cards->rerolls;
    if (cards->offerKind == OFFER_ABILITY)
    {
        if (!DealAbilityOffer(player, *cards))
            DealStatOffer(player, *cards);
    }
    else
        DealStatOffer(player, *cards);
    SendOffer(player, *cards);
    SendState(player, *cards);
    return true;
}

bool Banish(Player* player, uint32 index, std::string& error)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded || cards->offer.empty())
    {
        error = "There is no card offer waiting.";
        return false;
    }
    if (cards->offerKind != OFFER_ABILITY)
    {
        error = "Only ability cards can be banished.";
        return false;
    }
    if (index < 1 || index > cards->offer.size())
    {
        error = "There is no card with that number.";
        return false;
    }
    if (cards->banishes == 0)
    {
        error = "You have no banishes left. You earn one every few levels.";
        return false;
    }
    Option const& option = cards->offer[index - 1];
    AbilityTemplate const* ability = FindAbility(option.id);
    if (ability && KnownRank(player, ability->firstSpell))
    {
        error = "You can't banish an ability you already know.";
        return false;
    }

    --cards->banishes;
    cards->banished.insert(option.id);

    // Replace that one card with a new one not already on the table.
    std::set<uint32> onTable;
    for (Option const& other : cards->offer)
        onTable.insert(other.id);
    std::vector<Candidate> fresh, rankUps;
    AbilityCandidates(player, *cards, onTable, fresh, rankUps);
    fresh.insert(fresh.end(), rankUps.begin(), rankUps.end());
    std::vector<bool> taken(fresh.size(), false);
    int replacement = PickWeighted(fresh, taken);
    if (replacement >= 0)
        cards->offer[index - 1] = AbilityOption(fresh[replacement]);
    else
        cards->offer.erase(cards->offer.begin() + (index - 1));

    if (cards->offer.empty())
        FinishPick(player, *cards, OFFER_NONE);
    else
    {
        SendOffer(player, *cards);
        SendState(player, *cards);
    }
    return true;
}

bool Skip(Player* player, std::string& error)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded || cards->offer.empty())
    {
        error = "There is no card offer to skip.";
        return false;
    }
    uint32 gold = SkipGold(player);
    player->ModifyMoney(int32(gold));
    std::ostringstream text;
    text << "WC~picked~Skipped: you take " << (gold / 10000) << "g " << (gold / 100 % 100) << "s " << (gold % 100) << "c instead.";
    Send(player, text.str());
    FinishPick(player, *cards, cards->offerKind);
    return true;
}

// ============================================================================
// Host / GM tools
// ============================================================================

uint32 SpellForCardName(std::string const& name)
{
    auto lower = [](std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(tolower(c)); });
        return text;
    };
    std::string wanted = lower(name);
    while (!wanted.empty() && wanted.back() == ' ')
        wanted.pop_back();
    for (AbilityTemplate const& ability : sAbilities)
        if (SpellEntry const* spell = Spell(ability.firstSpell))
            if (lower(spell->SpellName[0]) == wanted)
                return ability.firstSpell;
    return 0;
}

bool GiveAbility(Player* target, uint32 cardOrSpellId, std::string& result)
{
    PlayerCards* cards = Cards(target);
    AbilityTemplate const* ability = FindAbilityForCommand(cardOrSpellId);
    if (!cards || !ability)
    {
        result = "No ability card has that card or spell id.";
        return false;
    }
    uint32 spellId = BestRankFor(ability->firstSpell, target->GetLevel());
    if (!spellId)
        spellId = ability->firstSpell;
    LearnAbility(target, *cards, ability->cardId, spellId);
    SpellEntry const* spell = Spell(spellId);
    result = std::string("Gave ") + target->GetName() + " " + (spell ? spell->SpellName[0] : "?") + " (Rank " + std::to_string(RankOf(spellId)) + ").";
    SendCards(target, *cards);
    return true;
}

bool TakeAbility(Player* target, uint32 cardOrSpellId, std::string& result)
{
    PlayerCards* cards = Cards(target);
    AbilityTemplate const* ability = FindAbilityForCommand(cardOrSpellId);
    if (!cards || !ability)
    {
        result = "No ability card has that card or spell id.";
        return false;
    }
    cards->abilities.erase(ability->cardId);
    uint32 guard = 0;
    for (uint32 spell = ability->firstSpell; spell && guard < 32; spell = NextRank(spell), ++guard)
        if (target->HasSpell(spell))
            target->RemoveSpell(spell, false, false);
    SpellEntry const* spell = Spell(ability->firstSpell);
    result = std::string("Took ") + (spell ? spell->SpellName[0] : "?") + " from " + target->GetName() + ".";
    SendCards(target, *cards);
    return true;
}

bool AddPick(Player* target, bool stat, uint32 count, std::string& result)
{
    PlayerCards* cards = Cards(target);
    if (!cards)
    {
        result = "That player has no cards loaded.";
        return false;
    }
    count = std::max<uint32>(1, std::min<uint32>(count, 100));
    if (stat)
        cards->statPicks += count;
    else
        cards->abilityPicks += count;
    DealNext(target, *cards);
    SendOffer(target, *cards);
    SendState(target, *cards);
    result = std::string("Gave ") + target->GetName() + " " + std::to_string(count) + (stat ? " stat" : " ability") + " pick(s).";
    return true;
}

bool AddStat(Player* target, uint32 statId, float value, std::string& result)
{
    PlayerCards* cards = Cards(target);
    StatTemplate const* stat = FindStat(statId);
    if (!cards || !stat)
    {
        result = "Unknown stat. " + ListStats();
        return false;
    }
    AddStatTotal(*cards, uint8(statId), value);
    ++cards->statCards[uint8(statId)];
    ApplyStats(target, *cards);
    SendStats(target, *cards);
    result = std::string(target->GetName()) + " now has " + Num(StatTotal(cards, uint8(statId))) + "% " + stat->name + ".";
    return true;
}

bool ResetCards(Player* target, std::string& result)
{
    PlayerCards* cards = Cards(target);
    if (!cards)
    {
        result = "That player has no cards loaded.";
        return false;
    }
    for (auto const& itr : cards->abilities)
    {
        AbilityTemplate const* ability = FindAbility(itr.first);
        uint32 guard = 0;
        for (uint32 spell = ability ? ability->firstSpell : 0; spell && guard < 32; spell = NextRank(spell), ++guard)
            if (target->HasSpell(spell))
                target->RemoveSpell(spell, false, false);
    }
    cards->abilities.clear();
    cards->stats.clear();
    cards->statCards.clear();
    cards->banished.clear();
    ApplyStats(target, *cards);

    uint32 level = target->GetLevel();
    cards->abilityPicks = level > 1 ? level - 1 : 0;
    cards->statPicks = level / sSettings.statInterval;
    cards->rerolls = sSettings.rerollsAtStart + level / sSettings.rerollEvery;
    cards->banishes = sSettings.banishesAtStart + level / sSettings.banishEvery;
    cards->offer.clear();
    cards->offerKind = OFFER_NONE;
    DealNext(target, *cards);
    Sync(target);
    result = std::string("Reset ") + target->GetName() + "'s cards: every level is a pick again.";
    return true;
}

std::string Describe(Player* target)
{
    PlayerCards* cards = Cards(target);
    if (!cards)
        return "That player has no cards loaded.";
    uint32 statCount = 0;
    for (auto const& itr : cards->statCards)
        statCount += itr.second;
    std::ostringstream out;
    out << target->GetName() << ": " << cards->abilities.size() << " ability cards, " << statCount << " stat cards, "
        << cards->banished.size() << " banished. Waiting: " << cards->abilityPicks << " ability / " << cards->statPicks
        << " stat picks. Rerolls " << cards->rerolls << ", banishes " << cards->banishes << ".";
    return out.str();
}

std::string ListStats()
{
    std::ostringstream out;
    out << "Stats:";
    for (StatTemplate const& stat : StatList)
        out << " " << uint32(stat.id) << "=" << stat.name;
    return out.str();
}

// ============================================================================
// The host's GM tools
// ============================================================================

char const* RoleOf(Player const* player)
{
    if (!player || !player->GetSession())
        return nullptr;
    AccountTypes security = player->GetSession()->GetSecurity();
    if (security >= SEC_ADMINISTRATOR)
        return "Host";
    if (security >= SEC_GAMEMASTER)
        return "Co-host";
    return nullptr;
}

// Online players in the world, under the player map's read lock.
template <typename Fn>
static void ForEachOnlinePlayer(Fn fn)
{
    HashMapHolder<Player>::ReadGuard guard(HashMapHolder<Player>::GetLock());
    for (auto const& itr : sObjectAccessor.GetPlayers())
        if (itr.second && itr.second->IsInWorld() && itr.second->GetSession())
            fn(itr.second);
}

// ---- The GM action log ------------------------------------------------------
// GM commands that touch another player, kept for everyone to read (the
// addon's GM log) and told to the player they touched. Only the last few are
// kept, and only until the world restarts.

struct GmLogEntry
{
    std::string when;
    std::string actor;
    std::string role;
    std::string command;
    std::string target;
};

static std::mutex sGmLogLock;
static std::deque<GmLogEntry> sGmLog;
static size_t const GmLogSize = 100;

static std::string GmLogLine(GmLogEntry const& entry)
{
    return "WC~gmlog~" + entry.when + "~" + entry.actor + "~" + entry.role + "~" + entry.command + "~" + entry.target;
}

void OnGmCommand(Player* actor, std::string const& command, Player* selected)
{
    if (!actor || !actor->GetSession() || actor->GetSession()->GetSecurity() < SEC_MODERATOR)
        return;

    // Who it touched: a player named in it, else the one selected.
    Player* target = nullptr;
    std::stringstream words(command);
    std::string word;
    words >> word;  // the command's own name
    while (!target && words >> word)
    {
        if (!word.empty() && word[0] == '@')
            word = word.substr(1);
        if (word.size() < 2 || !isalpha(static_cast<unsigned char>(word[0])))
            continue;
        if (!normalizePlayerName(word))
            continue;
        Player* named = ObjectAccessor::FindPlayerByName(word.c_str());
        if (named && named != actor)
            target = named;
    }
    if (!target && selected && selected != actor)
        target = selected;
    if (!target)
        return;

    char when[16];
    time_t now = time(nullptr);
    strftime(when, sizeof(when), "%H:%M", localtime(&now));
    char const* role = RoleOf(actor);
    GmLogEntry entry { when, actor->GetName(), role ? role : "GM", Clean(command.substr(0, 120)), target->GetName() };
    {
        std::lock_guard<std::mutex> lock(sGmLogLock);
        sGmLog.push_back(entry);
        while (sGmLog.size() > GmLogSize)
            sGmLog.pop_front();
    }
    sWorld.SendGlobalText(GmLogLine(entry).c_str(), nullptr);
    ChatHandler(target).PSendSysMessage("|cffff8000[%s] %s|r used |cffffd100.%s|r on you.", entry.role.c_str(), entry.actor.c_str(), entry.command.c_str());
}

void SendGmLog(Player* player)
{
    std::deque<GmLogEntry> copy;
    {
        std::lock_guard<std::mutex> lock(sGmLogLock);
        copy = sGmLog;
    }
    Send(player, "WC~gmlogs~begin");
    for (GmLogEntry const& entry : copy)
        Send(player, GmLogLine(entry));
    Send(player, "WC~gmlogs~end");
}

// ---- [Host] / [Co-host] tags and the player list ---------------------------

void SendStaff(Player* only)
{
    std::vector<std::string> lines;
    lines.push_back("WC~staff~begin");
    ForEachOnlinePlayer([&](Player* player)
    {
        if (char const* role = RoleOf(player))
            lines.push_back(std::string("WC~staffer~") + player->GetName() + "~" + role);
    });
    lines.push_back("WC~staff~end");
    for (std::string const& line : lines)
    {
        if (only)
            Send(only, line);
        else
            sWorld.SendGlobalText(line.c_str(), nullptr);
    }
}

void SendPlayers(Player* player)
{
    std::vector<std::string> lines;
    ForEachOnlinePlayer([&](Player* online)
    {
        char const* role = RoleOf(online);
        std::ostringstream line;
        line << "WC~pl~" << online->GetName() << "~" << online->GetLevel() << "~" << uint32(online->GetClass()) << "~"
             << uint32(online->GetRace()) << "~" << online->GetCachedZoneId() << "~" << (role ? role : "");
        lines.push_back(line.str());
    });
    Send(player, "WC~players~begin");
    for (std::string const& line : lines)
        Send(player, line);
    Send(player, "WC~players~end");
}

// ---- The host's world settings ---------------------------------------------
// Saved in `wildcards_settings` (characters database: this world's own) and
// applied at once; they override the config file at the next start too.

static float sXpRate = 0.0f;   // 0: as the config file says

bool SetSetting(std::string const& key, std::string const& value, std::string& result)
{
    char* end = nullptr;
    double number = strtod(value.c_str(), &end);
    bool isNumber = end && end != value.c_str() && *end == '\0';
    if (!isNumber)
    {
        result = "Settings take a number: .wc set <xprate|cards|statevery|curse|friendly> <value>";
        return false;
    }

    std::string saved;
    if (key == "xprate")
    {
        float rate = std::max(0.5f, std::min(float(number), 10.0f));
        sXpRate = rate;
        sWorld.setConfig(CONFIG_FLOAT_RATE_XP_KILL, rate);
        sWorld.setConfig(CONFIG_FLOAT_RATE_XP_KILL_ELITE, rate);
        sWorld.setConfig(CONFIG_FLOAT_RATE_XP_QUEST, rate);
        sWorld.setConfig(CONFIG_FLOAT_RATE_XP_EXPLORE, rate);
        saved = Num(rate);
        result = "Experience rate is now " + saved + "x.";
    }
    else if (key == "cards")
    {
        sSettings.cardsPerOffer = std::max<uint32>(3, std::min<uint32>(uint32(number), 6));
        saved = std::to_string(sSettings.cardsPerOffer);
        result = "Card offers now deal " + saved + " cards.";
    }
    else if (key == "statevery")
    {
        sSettings.statInterval = std::max<uint32>(1, std::min<uint32>(uint32(number), 20));
        saved = std::to_string(sSettings.statInterval);
        result = "Stat card offers now come every " + saved + " levels.";
    }
    else if (key == "curse")
    {
        sSettings.curseChance = std::min<uint32>(uint32(std::max(0.0, number)), 100);
        saved = std::to_string(sSettings.curseChance);
        result = "Cursed stat cards now show up " + saved + "% of the time.";
    }
    else if (key == "friendly")
    {
        sSettings.friendlyFactions = number != 0.0;
        saved = sSettings.friendlyFactions ? "1" : "0";
        result = sSettings.friendlyFactions
            ? "Both factions' cities are friendly to everyone (from each player's next login)."
            : "Factions are enemies again (from each player's next login).";
    }
    else
    {
        result = "Unknown setting. Settings: xprate (0.5-10), cards (3-6), statevery (1-20), curse (0-100), friendly (0/1).";
        return false;
    }

    CharacterDatabase.PExecute("REPLACE INTO `wildcards_settings` (`name`, `value`) VALUES ('%s', '%s')", key.c_str(), saved.c_str());
    return true;
}

void SendSettings(Player* player)
{
    float xpRate = sXpRate > 0.0f ? sXpRate : sWorld.getConfig(CONFIG_FLOAT_RATE_XP_KILL);
    Send(player, "WC~setting~xprate~" + Num(xpRate));
    Send(player, "WC~setting~cards~" + std::to_string(sSettings.cardsPerOffer));
    Send(player, "WC~setting~statevery~" + std::to_string(sSettings.statInterval));
    Send(player, "WC~setting~curse~" + std::to_string(sSettings.curseChance));
    Send(player, std::string("WC~setting~friendly~") + (sSettings.friendlyFactions ? "1" : "0"));
    Send(player, "WC~settings~end");
}

} // namespace WildCards
