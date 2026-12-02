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
 *   WC~learn~<spellId>~<name>   a card taught a brand-new active spell: the addon puts it on the bar
 *   WC~rankup~<oldSpellId,...>~<newSpellId>~<rank>~<name>
 *                               a card ranked a spell up: the addon puts the new rank where the old ones are on the bars
 *   WC~err~<text>
 * Addon -> server: `.wc sync|open|pick <n>|reroll|banish <n>|skip`.
 */

#include "WildCards.h"
#include "Player.h"
#include "Chat.h"
#include "Database/DatabaseEnv.h"
#include "SpellMgr.h"
#include "SpellAuras.h"
#include "ObjectMgr.h"
#include "World.h"
#include "Log.h"
#include "Util.h"
#include "Utilities/Random.h"
#include "Config/Config.h"
#include "ObjectAccessor.h"
#include "Creature.h"
#include "Corpse.h"
#include "Map.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Group.h"
#include "SQLStorages.h"
#include "Item.h"
#include "LootMgr.h"
#include "Pet.h"

#include <algorithm>
#include <atomic>
#include <cctype>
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
    OFFER_NONE     = 0,
    OFFER_ABILITY  = 1,
    OFFER_STAT     = 2,
    OFFER_TALENT   = 3,     // talents from every class's trees (levels 10 and up)
    OFFER_ULTIMATE = 4,     // the strongest abilities and talents (levels 20, 40, 60); options are ability or talent cards
    OFFER_TEAM     = 5,     // a party member levelled up: three Common or Rare ability cards
    OFFER_PACK_COMMON = 6,  // a Sealed Card Pack opened: four ability cards, at least one of its rarity
    OFFER_PACK_RARE   = 7,
    OFFER_PACK_EPIC   = 8,
};
static uint8 const PACK_TIERS = 3;

// Talent cards get card ids past the pool's: TALENT_CARD_BASE + Talent.dbc id.
static uint32 const TALENT_CARD_BASE = 100000;
static uint8 const KIND_TALENT = 10;

// Server-side passive spells (migration 20261130100000) the stat cards and
// school sets cast on the player with their totals as the aura amounts.
enum WildCardsSpells : uint32
{
    SPELL_DODGE        = 60101,
    SPELL_HIT          = 60102,    // melee/ranged and spell hit
    SPELL_SPELL_CRIT   = 60103,
    SPELL_SPELL_DAMAGE = 60104,
    SPELL_HEALING      = 60105,
    SPELL_HASTE        = 60106,    // melee, ranged and casting speed
    SPELL_SPEED        = 60107,
    SPELL_SET_BASE     = 60110,    // + school: damage done in that school
};

static uint32 const CARD_READER_ENTRY = 990001;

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
    bool   talent     = false;  // a talent card: its ranks are in sTalentRanks
    uint8  row        = 0;      // talent: its tier in the tree
};

enum StatEffect : uint8
{
    EFFECT_UNIT_MOD_PCT,    // percent of one or more UnitMods (TOTAL_PCT)
    EFFECT_RESIST_FLAT,     // flat resistance to every magic school, scales with level
    EFFECT_CRIT,            // melee and ranged crit chance, percentage points
    EFFECT_XP,              // asked for by Player::GiveXP
    EFFECT_GOLD,            // asked for when looting money
    EFFECT_LIFESTEAL,       // asked for by Unit::DealDamage
    EFFECT_AURA,            // a server-side passive spell cast with the total as its amount
    EFFECT_COOLDOWN,        // asked for by Player::AddCooldown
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
    uint32      spell;      // EFFECT_AURA: the passive spell
    uint8       effects;    // EFFECT_AURA: how many of its effects take the amount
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
    { 13, "Dodge",            EFFECT_AURA,         { UNIT_MOD_END },            0, 0.25f, -10.0f,  30.0f, true,  SPELL_DODGE, 1 },
    { 22, "Spell Critical",   EFFECT_AURA,         { UNIT_MOD_END },            0, 0.25f, -10.0f,  40.0f, true,  SPELL_SPELL_CRIT, 1 },
    { 23, "Hit Chance",       EFFECT_AURA,         { UNIT_MOD_END },            0, 0.2f,  -10.0f,  15.0f, true,  SPELL_HIT, 2 },
    { 24, "Spell Damage",     EFFECT_AURA,         { UNIT_MOD_END },            0, 1.0f,  -50.0f, 300.0f, true,  SPELL_SPELL_DAMAGE, 1 },
    { 25, "Healing",          EFFECT_AURA,         { UNIT_MOD_END },            0, 1.0f,  -50.0f, 300.0f, true,  SPELL_HEALING, 1 },
    { 26, "Haste",            EFFECT_AURA,         { UNIT_MOD_END },            0, 0.5f,  -30.0f,  60.0f, true,  SPELL_HASTE, 3 },
    { 27, "Movement Speed",   EFFECT_AURA,         { UNIT_MOD_END },            0, 0.5f,  -30.0f,  60.0f, true,  SPELL_SPEED, 1 },
    { 28, "Cooldown Reduction", EFFECT_COOLDOWN,   { UNIT_MOD_END },            0, 0.5f,    0.0f,  50.0f, false },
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
    bool   talentCards     = true;      // talent offers from level 10
    bool   friendRevive    = true;      // friends can revive a dead player (.wc revive)
    bool   instanceScaling = true;      // dungeons scale to the group's size
    uint32 difficulty      = 100;       // percent health and damage of dungeon creatures
    bool   heroMode        = true;      // no classes: every character is a Hero (a warrior underneath)
    uint32 guardianChance  = 150;       // 1 in this many open-world creatures is a Card Guardian (0: none)
    uint32 championMinutes = 90;        // a Wild Card Champion every this many minutes (0: none)
    bool   teamCards       = true;      // a party member's level up deals the rest of the group a team card
    uint32 partyXpBonus    = 10;        // percent more kill XP per extra party member
    uint32 affixChance     = 8;         // 1 in this many open-world creatures has an affix (0: none)
};

static Settings sSettings;
static std::vector<AbilityTemplate> sAbilities;
static std::unordered_map<uint32, size_t> sAbilityByCard;    // card id -> index
static std::unordered_map<uint32, uint32> sCardBySpell;      // any rank -> card id
static std::unordered_map<uint32, std::vector<uint32>> sTalentRanks;    // talent card id -> its rank spells
// Evolutions: an evolved card (kind 4) -> the two cards it fuses (any rank).
static std::unordered_map<uint32, std::pair<uint32, uint32>> sEvolutions;

// Quests that give card picks (wildcards_quest_pick): Card Courier chains,
// zone finales (the end of a zone's big story) and bounties (every third one).
enum QuestPickKind : uint8
{
    QUEST_PICK_FINALE  = 0,
    QUEST_PICK_COURIER = 1,
    QUEST_PICK_BOUNTY  = 2,
};
struct QuestPick
{
    uint8 kind    = QUEST_PICK_FINALE;
    uint8 ability = 0;
    uint8 stat    = 0;
    uint8 talent  = 0;
};
static std::unordered_map<uint32, QuestPick> sQuestPicks;
static uint8 const KIND_CUSTOM = 2;
static uint8 const KIND_EVOLUTION = 4;
// The class realm's brand-new class spells (tools/build-class-spells.py):
// dealt only there, only to their own class.
static uint8 const KIND_CLASS_SPELL = 5;
static uint8 const KIND_CLASS_ULTIMATE = 6;
static uint32 const CLASS_SPELL_FIRST = 61000;     // the spells and their helpers
static uint32 const CLASS_SPELL_LAST = 63999;

static bool IsClassSpellCard(uint8 kind)
{
    return kind == KIND_CLASS_SPELL || kind == KIND_CLASS_ULTIMATE;
}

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
    uint32 talentPicks  = 0;
    uint32 ultimatePicks = 0;
    uint32 teamPicks    = 0;
    uint32 packPicks[PACK_TIERS] = {};          // Sealed Card Packs opened, by tier, offers still to deal
    uint32 bounties     = 0;                    // bounty board quests turned in
    uint32 respecs      = 0;
    uint32 rerolls      = 0;
    uint32 banishes     = 0;
    uint32 xpBank       = 0;
    uint32 bonusPicks   = 0;
    uint8  offerKind    = OFFER_NONE;
    std::vector<Option> offer;
    std::vector<uint32> pendingLearn;           // spells learned before the addon listened (starting abilities)
    std::set<uint32> shrines;                   // Card Shrines drawn from (gameobject guids)
    uint32 worldTimer   = 0;

    std::map<uint8, float> applied;             // what is applied to the unit right now
    uint32 appliedSets[MAX_SPELL_SCHOOL] = {};  // school set bonus percent applied
    uint32 checkTimer   = 0;
    bool   loaded       = false;
    uint32 powerTimer   = 0;
    uint32 sentPower[6] = {};
    bool   powerSent    = false;
};

// ============================================================================
// Helpers
// ============================================================================

static void ForgetCard(Player* player, struct AbilityTemplate const& ability);
void TryChampion(Player* player);
static void LoadPackGear();
static void GivePack(Player* player);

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

// Talent cards: the rank spells of a card (nullptr for an ability card).
static std::vector<uint32> const* TalentRanks(uint32 cardId)
{
    auto itr = sTalentRanks.find(cardId);
    return itr == sTalentRanks.end() ? nullptr : &itr->second;
}

// How many ranks of a talent card the player knows (0: none).
static uint32 TalentRankKnown(Player const* player, std::vector<uint32> const& ranks)
{
    uint32 known = 0;
    for (uint32 i = 0; i < ranks.size(); ++i)
        if (player->HasSpell(ranks[i]))
            known = i + 1;
    return known;
}

// The rank number (1-based) a card's spell is, ability or talent.
static uint32 CardRankOf(uint32 cardId, uint32 spellId)
{
    if (std::vector<uint32> const* ranks = TalentRanks(cardId))
    {
        for (uint32 i = 0; i < ranks->size(); ++i)
            if ((*ranks)[i] == spellId)
                return i + 1;
        return 1;
    }
    uint8 rank = sSpellMgr.GetSpellRank(spellId);
    return rank ? rank : 1;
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

// The card kind letter the addon shows: a ability, r racial, c Wild Card,
// e evolution, t talent, k class spell, x class ultimate.
static char const* KindLetter(AbilityTemplate const* ability)
{
    if (!ability)
        return "a";
    if (ability->talent)
        return "t";
    switch (ability->kind)
    {
        case 1: return "r";
        case KIND_CUSTOM: return "c";
        case KIND_EVOLUTION: return "e";
        case KIND_CLASS_SPELL: return "k";
        case KIND_CLASS_ULTIMATE: return "x";
        default: return "a";
    }
}

// Whether a card belongs to this realm, for this player. The class realm deals
// only the player's own class's new spells and its own class's talents; the
// Wild Cards realm deals everything else.
static bool InThisRealm(Player const* player, AbilityTemplate const& ability)
{
    if (ClassRealm())
    {
        if (ability.talent)
            return ability.classId == player->GetClass();
        return IsClassSpellCard(ability.kind) && ability.classId == player->GetClass();
    }
    return !IsClassSpellCard(ability.kind);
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
        case EFFECT_AURA:
            return std::round(total);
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
        case EFFECT_AURA:
            if (!apply)
                player->RemoveAurasDueToSpell(stat.spell);
            else if (player->IsAlive())
            {
                int32 bp = int32(amount);
                player->CastCustomSpell(player, stat.spell, bp,
                    stat.effects >= 2 ? optional<int32>(bp) : optional<int32>(),
                    stat.effects >= 3 ? optional<int32>(bp) : optional<int32>(), true);
            }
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
        // A passive aura can go (death, a dispel-all): cast it again.
        if (stat.effect == EFFECT_AURA && current != 0.0f && !player->HasAura(stat.spell))
            current = 0.0f;
        if (wanted == current)
            continue;
        ApplyAmount(player, stat, current, false);
        ApplyAmount(player, stat, wanted, true);
        current = wanted;
    }
}

// ---- School sets ------------------------------------------------------------
// Owning several ability cards of one school raises the damage done in it.

static uint32 const SetTiers[][2] = { { 3, 3 }, { 5, 6 }, { 7, 10 }, { 10, 15 } };   // cards, percent
static char const* const SchoolNames[MAX_SPELL_SCHOOL] = { "Physical", "Holy", "Fire", "Nature", "Frost", "Shadow", "Arcane" };

static void CountSchools(PlayerCards const& cards, uint32 counts[MAX_SPELL_SCHOOL])
{
    for (uint32 school = 0; school < MAX_SPELL_SCHOOL; ++school)
        counts[school] = 0;
    for (auto const& itr : cards.abilities)
    {
        if (itr.first >= TALENT_CARD_BASE)
            continue;
        if (SpellEntry const* spell = sSpellMgr.GetSpellEntry(itr.second.spellId))
            if (spell->School < MAX_SPELL_SCHOOL)
                ++counts[spell->School];
    }
}

static uint32 SetBonus(uint32 count)
{
    uint32 bonus = 0;
    for (auto const& tier : SetTiers)
        if (count >= tier[0])
            bonus = tier[1];
    return bonus;
}

static void ApplySets(Player* player, PlayerCards& cards)
{
    uint32 counts[MAX_SPELL_SCHOOL];
    CountSchools(cards, counts);
    for (uint32 school = 0; school < MAX_SPELL_SCHOOL; ++school)
    {
        uint32 wanted = SetBonus(counts[school]);
        uint32 spell = SPELL_SET_BASE + school;
        if (cards.appliedSets[school] && !player->HasAura(spell))
            cards.appliedSets[school] = 0;
        if (wanted == cards.appliedSets[school])
            continue;
        player->RemoveAurasDueToSpell(spell);
        cards.appliedSets[school] = 0;
        if (wanted && player->IsAlive())
        {
            player->CastCustomSpell(player, spell, int32(wanted), optional<int32>(), optional<int32>(), true);
            cards.appliedSets[school] = wanted;
        }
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
    uint32 other = cards.talentPicks + cards.ultimatePicks + cards.teamPicks;
    for (uint32 packs : cards.packPicks)
        other += packs;
    line << "WC~state~" << cards.abilityPicks << "~" << cards.statPicks << "~" << cards.rerolls << "~"
         << cards.banishes << "~" << uint32(cards.offerKind) << "~" << cards.xpBank << "~" << bankMax << "~" << other;
    Send(player, line.str());
}

static std::string OptionLine(Player const* player, uint32 index, Option const& option)
{
    std::ostringstream line;
    line << "WC~opt~" << index << "~";
    if (option.kind == OFFER_ABILITY || option.kind == OFFER_TALENT)
    {
        AbilityTemplate const* ability = FindAbility(option.id);
        SpellEntry const* spell = Spell(option.spellId);
        std::vector<uint32> const* ranks = TalentRanks(option.id);
        uint32 rankFrom = 0;
        if (ranks)
            rankFrom = TalentRankKnown(player, *ranks);
        else if (uint32 known = ability ? KnownRank(player, ability->firstSpell) : 0)
            rankFrom = RankOf(known);
        line << (ranks ? "t~" : "a~") << option.id << "~" << option.spellId << "~" << rankFrom << "~"
             << CardRankOf(option.id, option.spellId) << "~" << uint32(option.rarity) << "~" << uint32(ability ? ability->classId : 0) << "~"
             << (spell ? spell->SpellIconID : 0) << "~" << (spell ? spell->School : 0) << "~"
             << (spell ? spell->powerType : 0) << "~" << (spell ? spell->manaCost : 0) << "~"
             << Clean(spell ? spell->SpellName[0] : "Unknown") << "~" << (ranks ? ranks->size() : 0) << "~"
             << (ranks ? "a" : KindLetter(ability));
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
    // a ability, s stat, t talent, u ultimate, m team, c/r/e Common, Rare and Epic pack
    char const* kinds[] = { "", "a", "s", "t", "u", "m", "c", "r", "e" };
    head << "WC~offer~" << kinds[std::min<uint8>(cards.offerKind, OFFER_PACK_EPIC)] << "~" << cards.offer.size() << "~" << SkipGold(player);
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
        std::vector<uint32> const* ranks = TalentRanks(itr.first);
        std::ostringstream line;
        line << "WC~card~" << itr.first << "~" << itr.second.spellId << "~" << CardRankOf(itr.first, itr.second.spellId) << "~"
             << uint32(ability ? ability->classId : 0) << "~" << (spell ? spell->SpellIconID : 0) << "~"
             << Clean(spell ? spell->SpellName[0] : "Unknown") << "~" << (ranks ? "t" : "a") << "~" << (ranks ? ranks->size() : 0)
             << "~" << uint32(ability ? ability->rarity : 0) << "~" << (spell ? spell->School : 0);
        Send(player, line.str());
    }
    Send(player, "WC~cards~end");

    // School sets: how many cards of each school, the bonus now and the next step.
    uint32 counts[MAX_SPELL_SCHOOL];
    CountSchools(cards, counts);
    Send(player, "WC~sets~begin");
    for (uint32 school = 0; school < MAX_SPELL_SCHOOL; ++school)
    {
        if (!counts[school])
            continue;
        uint32 nextAt = 0, nextBonus = 0;
        for (auto const& tier : SetTiers)
            if (counts[school] < tier[0])
            {
                nextAt = tier[0];
                nextBonus = tier[1];
                break;
            }
        std::ostringstream line;
        line << "WC~set~" << school << "~" << SchoolNames[school] << "~" << counts[school] << "~" << SetBonus(counts[school])
             << "~" << nextAt << "~" << nextBonus;
        Send(player, line.str());
    }
    Send(player, "WC~sets~end");
}

// Every card in the game, for the card book.
void SendBook(Player* player)
{
    Send(player, "WC~book~begin");
    for (AbilityTemplate const& ability : sAbilities)
    {
        SpellEntry const* spell = Spell(ability.firstSpell);
        if (!spell || !InThisRealm(player, ability))
            continue;
        std::ostringstream line;
        line << "WC~bk~" << ability.cardId << "~" << ability.firstSpell << "~" << uint32(ability.classId) << "~"
             << spell->SpellIconID << "~" << uint32(ability.rarity) << "~" << ability.minLevel << "~"
             << Clean(spell->SpellName[0]) << "~"
             << KindLetter(&ability);
        Send(player, line.str());
    }
    Send(player, "WC~book~end");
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
                              std::vector<Candidate>& fresh, std::vector<Candidate>& rankUps, bool withUltimates = false)
{
    uint32 level = player->GetLevel();
    // A Hero has no class: no class's cards are favoured, and cards that need
    // a class's stance, form, pet or totem are never dealt.
    uint8 playerClass = HeroMode() ? 0 : player->GetClass();
    for (AbilityTemplate const& ability : sAbilities)
    {
        if (ability.talent || exclude.count(ability.cardId) || cards.banished.count(ability.cardId))
            continue;
        if (!InThisRealm(player, ability))
            continue;
        // Class ultimates come in their own offers (DealUltimateOffer).
        if (ability.kind == KIND_CLASS_ULTIMATE && !withUltimates)
            continue;
        if (ability.classOnly && ability.classId != playerClass)
            continue;
        bool evolution = ability.kind == KIND_EVOLUTION;
        if (evolution)
        {
            auto pair = sEvolutions.find(ability.cardId);
            if (pair == sEvolutions.end() || !cards.abilities.count(pair->second.first) || !cards.abilities.count(pair->second.second))
                continue;
        }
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
            if (evolution)
                weight = ability.weight * 3.0f;     // you have both halves: it shows up often
            fresh.push_back({ ability.cardId, best, weight });
        }
    }
}

static Option AbilityOption(Candidate const& candidate)
{
    Option option;
    option.kind = candidate.cardId >= TALENT_CARD_BASE ? OFFER_TALENT : OFFER_ABILITY;
    option.id = candidate.cardId;
    option.spellId = candidate.spellId;
    if (AbilityTemplate const* ability = FindAbility(candidate.cardId))
        option.rarity = ability->rarity;
    return option;
}

// Talent cards the player could take now: a new talent once its tier's level
// is reached (tier 1 at 10, each tier 5 levels later), a rank every 2 levels.
// levelBonus lets ultimate offers reach a tier or two early.
static void TalentCandidates(Player const* player, PlayerCards const& cards, std::set<uint32> const& exclude,
                             uint32 levelBonus, uint8 minRow, std::vector<Candidate>& out)
{
    uint32 level = player->GetLevel() + levelBonus;
    uint8 playerClass = HeroMode() ? 0 : player->GetClass();
    for (AbilityTemplate const& ability : sAbilities)
    {
        if (!ability.talent || ability.row < minRow || ability.minLevel > level)
            continue;
        if (!InThisRealm(player, ability))
            continue;
        if (exclude.count(ability.cardId) || cards.banished.count(ability.cardId))
            continue;
        std::vector<uint32> const* ranks = TalentRanks(ability.cardId);
        if (!ranks)
            continue;
        uint32 known = TalentRankKnown(player, *ranks);
        if (known >= ranks->size())
            continue;
        if (known && level < ability.minLevel + known * 2)
            continue;
        float weight = ability.weight * RarityWeight[std::min<uint8>(ability.rarity, MAX_RARITY - 1)];
        if (ability.classId == playerClass)
            weight *= sSettings.ownClassWeight;
        if (known)
            weight *= sSettings.rankUpWeight;
        out.push_back({ ability.cardId, (*ranks)[known], weight });
    }
}

static void FillOffer(PlayerCards& cards, std::vector<Candidate> const& pool, uint32 count)
{
    std::vector<bool> taken(pool.size(), false);
    while (cards.offer.size() < count)
    {
        int index = PickWeighted(pool, taken);
        if (index < 0)
            break;
        taken[index] = true;
        cards.offer.push_back(AbilityOption(pool[index]));
    }
}

static bool DealTalentOffer(Player const* player, PlayerCards& cards)
{
    cards.offer.clear();
    std::vector<Candidate> pool;
    TalentCandidates(player, cards, {}, 0, 0, pool);
    FillOffer(cards, pool, std::max<uint32>(1, sSettings.cardsPerOffer));
    cards.offerKind = cards.offer.empty() ? OFFER_NONE : OFFER_TALENT;
    return !cards.offer.empty();
}

// Ultimates: the top-tier talents (two tiers early) and the epic and
// legendary abilities, every card shown as legendary.
static bool DealUltimateOffer(Player const* player, PlayerCards& cards)
{
    cards.offer.clear();
    if (ClassRealm())
    {
        // The class's own ultimates (new, or a rank up the level allows),
        // always dealt, then its top talents to fill the offer.
        std::vector<Candidate> fresh, rankUps, ultimates, talents;
        AbilityCandidates(player, cards, {}, fresh, rankUps, true);
        for (std::vector<Candidate> const* list : { &fresh, &rankUps })
            for (Candidate const& candidate : *list)
                if (AbilityTemplate const* ability = FindAbility(candidate.cardId))
                    if (ability->kind == KIND_CLASS_ULTIMATE)
                        ultimates.push_back(candidate);
        for (Candidate const& candidate : ultimates)
            cards.offer.push_back(AbilityOption(candidate));
        if (sSettings.talentCards)
        {
            TalentCandidates(player, cards, {}, 10, 3, talents);
            if (talents.size() < 2)
                TalentCandidates(player, cards, {}, 10, 0, talents);
        }
        FillOffer(cards, talents, std::max<uint32>(std::max<uint32>(1, sSettings.cardsPerOffer), uint32(ultimates.size())));
        for (Option& option : cards.offer)
            option.rarity = RARITY_LEGENDARY;
        cards.offerKind = cards.offer.empty() ? OFFER_NONE : OFFER_ULTIMATE;
        return !cards.offer.empty();
    }
    std::vector<Candidate> pool, fresh, rankUps;
    if (sSettings.talentCards)
        TalentCandidates(player, cards, {}, 10, 3, pool);
    AbilityCandidates(player, cards, {}, fresh, rankUps);
    for (Candidate const& candidate : fresh)
        if (AbilityTemplate const* ability = FindAbility(candidate.cardId))
            if (ability->rarity >= RARITY_EPIC)
                pool.push_back({ candidate.cardId, candidate.spellId, candidate.weight * 8.0f });
    if (pool.size() < 2)
        TalentCandidates(player, cards, {}, 10, 0, pool);
    FillOffer(cards, pool, std::max<uint32>(1, sSettings.cardsPerOffer));
    for (Option& option : cards.offer)
        option.rarity = RARITY_LEGENDARY;
    cards.offerKind = cards.offer.empty() ? OFFER_NONE : OFFER_ULTIMATE;
    return !cards.offer.empty();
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

    // An evolution you can make (you hold both of its cards) always gets a slot.
    std::vector<Candidate> evolutions;
    for (size_t i = fresh.size(); i-- > 0;)
        if (AbilityTemplate const* ability = FindAbility(fresh[i].cardId))
            if (ability->kind == KIND_EVOLUTION)
            {
                evolutions.push_back(fresh[i]);
                fresh.erase(fresh.begin() + i);
            }
    if (!evolutions.empty() && cards.offer.size() < count)
        cards.offer.push_back(AbilityOption(evolutions[urand(0, evolutions.size() - 1)]));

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

// Team cards: a party member levelled up. Three Common or Rare ability cards.
static bool DealTeamOffer(Player const* player, PlayerCards& cards)
{
    std::vector<Candidate> fresh, rankUps, pool;
    AbilityCandidates(player, cards, {}, fresh, rankUps);
    for (std::vector<Candidate> const* list : { &fresh, &rankUps })
        for (Candidate const& candidate : *list)
            if (AbilityTemplate const* ability = FindAbility(candidate.cardId))
                if (ability->rarity <= RARITY_RARE && ability->kind != KIND_EVOLUTION)
                    pool.push_back(candidate);
    cards.offer.clear();
    FillOffer(cards, pool, 3);
    cards.offerKind = cards.offer.empty() ? OFFER_NONE : OFFER_TEAM;
    return !cards.offer.empty();
}

// Sealed Card Packs: four ability cards, at least one of the pack's rarity
// (or the rarest left, when nothing that rare is).
static bool DealPackOffer(Player const* player, PlayerCards& cards, uint8 tier)
{
    std::vector<Candidate> fresh, rankUps;
    AbilityCandidates(player, cards, {}, fresh, rankUps);
    std::vector<Candidate> pool = fresh;
    pool.insert(pool.end(), rankUps.begin(), rankUps.end());
    cards.offer.clear();
    if (pool.empty())
    {
        cards.offerKind = OFFER_NONE;
        return false;
    }
    if (tier > RARITY_COMMON)
    {
        uint8 rarest = RARITY_COMMON;
        for (Candidate const& candidate : pool)
            if (AbilityTemplate const* ability = FindAbility(candidate.cardId))
                rarest = std::max(rarest, ability->rarity);
        uint8 floor = std::min(tier, rarest);
        // The guaranteed card, weighted only by the card's own weight: in a
        // pack, a rare card isn't rarer than another rare card.
        std::vector<Candidate> top;
        std::vector<size_t> where;
        for (size_t i = 0; i < pool.size(); ++i)
            if (AbilityTemplate const* ability = FindAbility(pool[i].cardId))
                if (ability->rarity >= floor)
                {
                    Candidate candidate = pool[i];
                    candidate.weight = std::max(ability->weight, 1.0f);
                    top.push_back(candidate);
                    where.push_back(i);
                }
        std::vector<bool> taken(top.size(), false);
        int index = PickWeighted(top, taken);
        if (index >= 0)
        {
            cards.offer.push_back(AbilityOption(top[index]));
            pool.erase(pool.begin() + where[index]);
        }
    }
    FillOffer(cards, pool, std::max<uint32>(1, sSettings.cardsPerOffer));
    cards.offerKind = uint8(OFFER_PACK_COMMON + tier);
    return true;
}

// On the class realm each class has only its own resource: no Rage Pool card
// for a mage, no Mana Pool card for a rogue.
static bool StatFitsClass(StatTemplate const& stat, uint8 playerClass)
{
    if (!ClassRealm() || !playerClass)
        return true;
    switch (stat.id)
    {
        case 30: return playerClass != CLASS_WARRIOR && playerClass != CLASS_ROGUE;           // Mana Pool
        case 31: return playerClass == CLASS_WARRIOR || playerClass == CLASS_DRUID;           // Rage Pool
        case 32: return playerClass == CLASS_ROGUE || playerClass == CLASS_DRUID;             // Energy Pool
        default: return true;
    }
}

static Option StatOption(uint32 level, std::set<uint8>& used, uint8 playerClass = 0)
{
    std::vector<StatTemplate const*> choices;
    for (StatTemplate const& stat : StatList)
        if (!used.count(stat.id) && StatFitsClass(stat, playerClass))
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
            if (other.curse && other.id != stat->id && StatFitsClass(other, playerClass))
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
        cards.offer.push_back(StatOption(player->GetLevel(), used, player->GetClass()));
    cards.offerKind = OFFER_STAT;
    return true;
}

// Deal the next waiting offer: ultimates, abilities, talents, then stats.
static void DealNext(Player* player, PlayerCards& cards)
{
    if (cards.offerKind != OFFER_NONE)
        return;
    while (cards.ultimatePicks > 0)
    {
        if (DealUltimateOffer(player, cards))
            return;
        --cards.ultimatePicks;
        ++cards.abilityPicks;
    }
    while (cards.abilityPicks > 0)
    {
        if (DealAbilityOffer(player, cards))
            return;
        // Nothing left to learn at this level: turn the pick into a stat pick.
        --cards.abilityPicks;
        ++cards.statPicks;
        Send(player, ClassRealm() ? "WC~picked~No new class spells or ranks to learn at this level: you get a stat card instead."
                                  : "WC~picked~No new abilities to learn right now: you get a stat card instead.");
    }
    while (cards.talentPicks > 0)
    {
        if (sSettings.talentCards && DealTalentOffer(player, cards))
            return;
        // No talent to take (or talent cards are off): a stat pick instead.
        --cards.talentPicks;
        ++cards.statPicks;
    }
    while (cards.teamPicks > 0)
    {
        if (DealTeamOffer(player, cards))
            return;
        --cards.teamPicks;          // nothing Common or Rare left to learn
        ++cards.statPicks;
    }
    for (uint8 tier = 0; tier < PACK_TIERS; ++tier)
        while (cards.packPicks[tier] > 0)
        {
            if (DealPackOffer(player, cards, tier))
                return;
            --cards.packPicks[tier];
            ++cards.statPicks;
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
    else if (kind == OFFER_TALENT && cards.talentPicks > 0)
        --cards.talentPicks;
    else if (kind == OFFER_ULTIMATE && cards.ultimatePicks > 0)
        --cards.ultimatePicks;
    else if (kind == OFFER_TEAM && cards.teamPicks > 0)
        --cards.teamPicks;
    else if (kind >= OFFER_PACK_COMMON && kind <= OFFER_PACK_EPIC && cards.packPicks[kind - OFFER_PACK_COMMON] > 0)
        --cards.packPicks[kind - OFFER_PACK_COMMON];
    cards.offer.clear();
    cards.offerKind = OFFER_NONE;
    DealNext(player, cards);
    SendOffer(player, cards);
    SendState(player, cards);
}

static void LearnAbility(Player* player, PlayerCards& cards, uint32 cardId, uint32 spellId)
{
    // A talent's new rank replaces the one before it.
    std::vector<uint32> const* talentRanks = TalentRanks(cardId);
    if (talentRanks)
        for (uint32 rank : *talentRanks)
            if (rank != spellId && player->HasSpell(rank))
                player->RemoveSpell(rank, false, false);
    // An ability's new rank joins the ones before it in the spellbook, but the
    // game only moves a new rank onto the action bars for the few spells its
    // own data chains that way: the addon puts it where the old rank was.
    std::string oldRanks;
    if (AbilityTemplate const* ability = talentRanks ? nullptr : FindAbility(cardId))
    {
        uint32 guard = 0;
        for (uint32 rank = ability->firstSpell; rank && rank != spellId && guard < 32; rank = NextRank(rank), ++guard)
            if (player->HasSpell(rank))
                oldRanks += (oldRanks.empty() ? "" : ",") + std::to_string(rank);
    }
    if (!player->HasSpell(spellId))
    {
        player->LearnSpell(spellId, false);
        SpellEntry const* spell = Spell(spellId);
        if (!oldRanks.empty() && spell && !spell->IsPassiveSpell() && player->IsInWorld())
            Send(player, "WC~rankup~" + oldRanks + "~" + std::to_string(spellId) + "~"
                + std::to_string(CardRankOf(cardId, spellId)) + "~" + Clean(spell->SpellName[0]));
    }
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
        if (option.kind == OFFER_ABILITY || option.kind == OFFER_TALENT)
            out << (option.kind == OFFER_TALENT ? "t:" : "a:") << option.id << ":" << option.spellId << ":" << uint32(option.rarity) << ";";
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
        if (f.size() >= 4 && (f[0] == "a" || f[0] == "t"))
        {
            option.kind = f[0] == "t" ? OFFER_TALENT : OFFER_ABILITY;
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
    sSettings.talentCards     = sConfig.GetBoolDefault("WildCards.TalentCards", true);
    sSettings.friendRevive    = sConfig.GetBoolDefault("WildCards.FriendRevive", true);
    sSettings.instanceScaling = sConfig.GetBoolDefault("WildCards.InstanceScaling", true);
    sSettings.difficulty      = std::min<uint32>(std::max<int32>(sConfig.GetIntDefault("WildCards.Difficulty", 100), 50), 200);
    sSettings.heroMode        = sConfig.GetBoolDefault("WildCards.HeroMode", true) && !ClassRealm();
    sSettings.guardianChance  = std::max<int32>(sConfig.GetIntDefault("WildCards.GuardianChance", 150), 0);
    sSettings.championMinutes = std::max<int32>(sConfig.GetIntDefault("WildCards.ChampionMinutes", 90), 0);
    sSettings.teamCards       = sConfig.GetBoolDefault("WildCards.TeamCards", true);
    sSettings.partyXpBonus    = std::min<uint32>(std::max<int32>(sConfig.GetIntDefault("WildCards.PartyXpBonus", 10), 0), 100);
    sSettings.affixChance     = std::max<int32>(sConfig.GetIntDefault("WildCards.AffixChance", 8), 0);

    sAbilities.clear();
    sAbilityByCard.clear();
    sCardBySpell.clear();
    sTalentRanks.clear();
    sEvolutions.clear();
    sQuestPicks.clear();

    if (std::unique_ptr<QueryResult> picks = WorldDatabase.Query(
            "SELECT `quest_id`, `kind`, `ability`, `stat`, `talent` FROM `wildcards_quest_pick`"))
    {
        do
        {
            Field* f = picks->Fetch();
            QuestPick& pick = sQuestPicks[f[0].GetUInt32()];
            pick.kind = f[1].GetUInt8();
            pick.ability = f[2].GetUInt8();
            pick.stat = f[3].GetUInt8();
            pick.talent = f[4].GetUInt8();
        } while (picks->NextRow());
    }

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

    // Talent cards: every class's talents, from the game's own talent data.
    // A talent already in the pool as an ability card (an active 31-pointer)
    // stays an ability card.
    uint32 talents = 0;
    for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
    {
        TalentEntry const* talent = sTalentStore.LookupEntry(i);
        if (!talent)
            continue;
        TalentTabEntry const* tab = sTalentTabStore.LookupEntry(talent->TalentTab);
        if (!tab)
            continue;
        uint8 classId = 0;
        for (uint8 c = 1; c < 32; ++c)
            if (tab->ClassMask == (1u << (c - 1)))
                classId = c;
        if (!classId)
            continue;
        std::vector<uint32> ranks;
        for (uint32 r = 0; r < MAX_TALENT_RANK; ++r)
            if (talent->RankID[r] && Spell(talent->RankID[r]))
                ranks.push_back(talent->RankID[r]);
        if (ranks.empty() || sCardBySpell.count(ranks[0]))
            continue;

        AbilityTemplate card;
        card.cardId = TALENT_CARD_BASE + talent->TalentID;
        card.firstSpell = ranks[0];
        card.classId = classId;
        card.kind = KIND_TALENT;
        card.talent = true;
        card.row = uint8(std::min<uint32>(talent->Row, 6));
        card.rarity = card.row <= 1 ? RARITY_COMMON : card.row <= 3 ? RARITY_RARE : card.row <= 5 ? RARITY_EPIC : RARITY_LEGENDARY;
        card.minLevel = 10 + card.row * 5;
        card.weight = 100.0f;
        sAbilityByCard[card.cardId] = sAbilities.size();
        for (uint32 rank : ranks)
            sCardBySpell[rank] = card.cardId;
        sTalentRanks[card.cardId] = ranks;
        sAbilities.push_back(card);
        ++talents;
    }

    // Evolutions: the cards each evolved card fuses, by any rank of their spells.
    if (std::unique_ptr<QueryResult> evolutions = WorldDatabase.Query("SELECT `card_id`, `spell_a`, `spell_b` FROM `wildcards_evolution`"))
    {
        do
        {
            Field* f = evolutions->Fetch();
            // spell_a/b are spell ids: look them up as spells first, since a
            // spell id like 133 is also some other card's id.
            AbilityTemplate const* a = FindAbilityForCommand(f[1].GetUInt32());
            AbilityTemplate const* b = FindAbilityForCommand(f[2].GetUInt32());
            AbilityTemplate const* evolved = FindAbility(f[0].GetUInt32());
            if (a && b && evolved && evolved->kind == KIND_EVOLUTION)
                sEvolutions[f[0].GetUInt32()] = { a->cardId, b->cardId };
            else
                sLog.Out(LOG_DBERROR, LOG_LVL_MINIMAL, "Wild Cards: evolution %u (spells %u + %u) has a missing card; skipped.",
                    f[0].GetUInt32(), f[1].GetUInt32(), f[2].GetUInt32());
        } while (evolutions->NextRow());
    }
    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL, ">> Wild Cards: %u evolutions loaded.", uint32(sEvolutions.size()));

    LoadPackGear();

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

    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL, ">> Wild Cards: %u ability cards loaded (%u skipped), %u talent cards, %u stat cards, %u cards per offer, stat offer every %u levels.",
        uint32(sAbilities.size()) - talents, skipped, talents, uint32(sizeof(StatList) / sizeof(StatList[0])), sSettings.cardsPerOffer, sSettings.statInterval);
}

// ============================================================================
// Heroes
// ============================================================================
// With Hero mode on there are no classes: every character is created as a
// warrior (the client shows the class as "Hero"), can use every weapon and
// armor, starts with two random ability cards and gets everything else from
// cards. Characters made before Hero mode are turned into Heroes at their
// next login (migration 20261130110001 lists them).

struct Proficiency
{
    uint32 spell;
    uint16 skill;
    bool   weapon;      // weapon skills grow with level; armor is learned or not
};

static Proficiency const HeroProficiencies[] =
{
    { 196, 44, true }, { 197, 172, true }, { 198, 54, true }, { 199, 160, true }, { 200, 229, true },
    { 201, 43, true }, { 202, 55, true }, { 227, 136, true }, { 264, 45, true }, { 266, 46, true },
    { 1180, 173, true }, { 2567, 176, true }, { 5011, 226, true }, { 5009, 228, true }, { 15590, 473, true },
    { 674, 118, false }, { 9078, 415, false }, { 9077, 414, false }, { 8737, 413, false }, { 750, 293, false },
    { 9116, 433, false },
};

// The ranged attacks that go with those weapons.
static uint32 const HeroShots[] = { 5019, 2480, 7918, 7919, 2764 };

bool HeroMode()
{
    return sSettings.enabled && sSettings.heroMode;
}

uint8 CreationClass(uint8 requested)
{
    return HeroMode() ? uint8(CLASS_WARRIOR) : requested;
}

// ============================================================================
// Wild Cards: Classes (the class realm)
// ============================================================================
// A second world server (mangosd-classes.conf: RealmID 2, its own characters
// database, WildCards.ClassRealm = 1) shares the world database with the Wild
// Cards realm. There, classes are as in the original game: trainers teach
// class spells, each class keeps its own resource and starting spells, and
// level ups deal the class's own brand-new spells (card kinds 5 and 6), its
// own talents and stat cards. The world data the Wild Cards realm changed is
// put back in memory at startup (PrepareClassRealm), from tables migration
// 20261203100001 filled from the original world.

bool ClassRealm()
{
    static bool const classRealm = sConfig.GetBoolDefault("WildCards.ClassRealm", false);
    return classRealm;
}

char const* TrainerTable(bool templates)
{
    if (!ClassRealm())
        return templates ? "npc_trainer_template" : "npc_trainer";
    return templates
        ? "(SELECT * FROM `npc_trainer_template` UNION ALL SELECT * FROM `wildcards_class_npc_trainer_template`) AS `trainers`"
        : "npc_trainer";
}

void PrepareClassRealm()
{
    if (!ClassRealm())
        return;

    // Class trainers get their trainer templates and trainer flags back.
    uint32 trainers = 0;
    if (std::unique_ptr<QueryResult> result = WorldDatabase.Query(
            "SELECT `entry`, `patch`, `trainer_id`, `npc_flags` FROM `wildcards_class_trainer_creature` ORDER BY `entry`, `patch`"))
    {
        do
        {
            Field* f = result->Fetch();
            if (f[1].GetUInt32() > sWorld.GetWowPatch())
                continue;
            if (CreatureInfo* info = const_cast<CreatureInfo*>(sObjectMgr.GetCreatureTemplate(f[0].GetUInt32())))
            {
                info->trainer_id = f[2].GetUInt32();
                info->npc_flags = f[3].GetUInt32();
                ++trainers;
            }
        } while (result->NextRow());
    }

    // Starting spells and action bars as in the original game (warriors start
    // with Battle Stance and Heroic Strike again).
    if (std::unique_ptr<QueryResult> result = WorldDatabase.Query("SELECT `race`, `class`, `spell` FROM `wildcards_class_create_spell`"))
    {
        do
        {
            Field* f = result->Fetch();
            if (PlayerInfo* info = const_cast<PlayerInfo*>(sObjectMgr.GetPlayerInfo(f[0].GetUInt32(), f[1].GetUInt32())))
                if (std::find(info->spell.begin(), info->spell.end(), f[2].GetUInt32()) == info->spell.end())
                    info->spell.push_back(f[2].GetUInt32());
        } while (result->NextRow());
    }
    if (std::unique_ptr<QueryResult> result = WorldDatabase.Query(
            "SELECT `race`, `class`, `button`, `action`, `type` FROM `wildcards_class_create_action` ORDER BY `race`, `class`, `button`"))
    {
        std::set<PlayerInfo*> cleared;
        do
        {
            Field* f = result->Fetch();
            PlayerInfo* info = const_cast<PlayerInfo*>(sObjectMgr.GetPlayerInfo(f[0].GetUInt32(), f[1].GetUInt32()));
            if (!info)
                continue;
            if (cleared.insert(info).second)
                info->action.clear();
            info->action.push_back(PlayerCreateInfoAction(f[2].GetUInt8(), f[3].GetUInt32(), f[4].GetUInt8()));
        } while (result->NextRow());
    }

    // Warriors and rogues have no mana here.
    for (uint8 cls : { uint8(CLASS_WARRIOR), uint8(CLASS_ROGUE) })
        if (PlayerClassInfo const* info = sObjectMgr.GetPlayerClassInfo(cls))
            if (info->levelInfo)
                for (uint32 level = 0; level < sWorld.getConfig(CONFIG_UINT32_MAX_PLAYER_LEVEL); ++level)
                    info->levelInfo[level].basemana = 0;

    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL, ">> Wild Cards: this is the class realm (%u class trainers back).", trainers);
}

// A new character on the class realm starts with its class's level 1 spell.
static void DealStartingClassSpell(Player* player, PlayerCards& cards)
{
    for (AbilityTemplate const& ability : sAbilities)
    {
        if (ability.kind != KIND_CLASS_SPELL || ability.classId != player->GetClass() || ability.minLevel > 1)
            continue;
        LearnAbility(player, cards, ability.cardId, ability.firstSpell);
        cards.pendingLearn.push_back(ability.firstSpell);
        return;
    }
}

// ---- Class spells the server finishes in code --------------------------------

static uint32 const RADIANT_CHARGE = 61150;    // first ranks (tools/build-class-spells.py)
static uint32 const SMOKE_STEP = 61310;
static uint32 const ECLIPSE = 61370;
static uint32 const PENANCE_BEAM = 61430;
static uint32 const PACK_HOWL = 61230;
static uint32 const SHADOW_TWIN = 990601;      // the creature Shadow Twin summons
static uint32 const HELPER_OFFSET = 1000;      // a class spell's helper: its id + 1000
static uint32 const HELPER2_OFFSET = 2000;     // and a second helper: + 2000

static uint32 FirstRank(uint32 spellId)
{
    uint32 first = sSpellMgr.GetFirstSpellInChain(spellId);
    return first ? first : spellId;
}

// Next to a unit: in front of it (toward `from`), or behind it.
static void TeleportBeside(Unit* mover, Unit* target, bool behind)
{
    float angle = behind ? target->GetOrientation() + M_PI_F : target->GetAngle(mover);
    float x, y, z;
    target->GetNearPoint(mover, x, y, z, mover->GetObjectBoundingRadius(), 1.0f, angle);
    float facing = std::atan2(target->GetPositionY() - y, target->GetPositionX() - x);
    mover->NearTeleportTo(x, y, z, facing, TELE_TO_NOT_LEAVE_COMBAT | TELE_TO_NOT_UNSUMMON_PET | TELE_TO_SPELL);
}

bool DummyEffect(Unit* caster, Unit* target, uint32 spellId)
{
    if (!caster || !target || spellId < CLASS_SPELL_FIRST || spellId > CLASS_SPELL_LAST)
        return false;
    uint32 first = FirstRank(spellId);
    if (first == SMOKE_STEP || first == ECLIPSE)
    {
        if (target != caster)
            TeleportBeside(caster, target, true);
        return true;
    }
    if (first == PACK_HOWL)
    {
        // The pet's share, when there is a pet.
        if (Pet* pet = caster->GetPet())
            caster->CastSpell(pet, spellId + HELPER_OFFSET, true);
        return true;
    }
    if (first == RADIANT_CHARGE)
    {
        if (target != caster)
            TeleportBeside(caster, target, false);
        bool hostile = caster->IsValidAttackTarget(target);
        caster->CastSpell(target, spellId + (hostile ? HELPER_OFFSET : HELPER2_OFFSET), true);
        return true;
    }
    return false;
}

uint32 CastSwap(Player* caster, uint32 spellId, Unit* target)
{
    if (!ClassRealm() || spellId < CLASS_SPELL_FIRST || spellId > CLASS_SPELL_LAST || !caster)
        return 0;
    if (FirstRank(spellId) != PENANCE_BEAM)
        return 0;
    // On an ally (or yourself, or nothing selected) the beam heals.
    if (!target || target == caster || !caster->IsValidAttackTarget(target))
        return spellId + HELPER_OFFSET;
    return 0;
}

bool HasOwnLook(uint32 spellId)
{
    return spellId >= CLASS_SPELL_FIRST && spellId <= CLASS_SPELL_LAST;
}

void OnSummoned(Unit* caster, Creature* summon, uint32 spellId)
{
    if (!caster || !summon || spellId < CLASS_SPELL_FIRST || spellId > CLASS_SPELL_LAST)
        return;
    if (summon->GetEntry() == SHADOW_TWIN)
    {
        // A copy of its caster's own body.
        summon->SetNativeDisplayId(caster->GetNativeDisplayId());
        summon->SetDisplayId(caster->GetNativeDisplayId());
    }
}

static void EnsureHeroGear(Player* player)
{
    uint16 levelMax = uint16(std::max<uint32>(player->GetLevel() * 5, 5));
    for (Proficiency const& p : HeroProficiencies)
    {
        if (!player->HasSpell(p.spell))
            player->LearnSpell(p.spell, false);
        if (!player->HasSkill(p.skill))
            player->SetSkill(p.skill, 1, p.weapon ? levelMax : 1);
    }
    for (uint32 shot : HeroShots)
        if (!player->HasSpell(shot))
            player->LearnSpell(shot, false);
}

// Whether a known spell is a class's own (its skill line is a class line):
// what a Hero only gets from cards.
static bool IsClassSpell(uint32 spellId)
{
    SkillLineAbilityMapBounds bounds = sSpellMgr.GetSkillLineAbilityMapBoundsBySpellId(spellId);
    for (auto itr = bounds.first; itr != bounds.second; ++itr)
        if (SkillLineEntry const* line = sSkillLineStore.LookupEntry(itr->second->skillId))
            if (line->categoryId == SKILL_CATEGORY_CLASS)
                return true;
    return false;
}

static bool OwnsCardSpell(PlayerCards const& cards, uint32 spellId)
{
    auto card = sCardBySpell.find(spellId);
    if (card == sCardBySpell.end())
        return false;
    auto owned = cards.abilities.find(card->second);
    if (owned == cards.abilities.end())
        return false;
    // Any rank up to the one the card holds.
    if (std::vector<uint32> const* ranks = TalentRanks(card->second))
        return std::find(ranks->begin(), ranks->end(), spellId) != ranks->end();
    return true;
}

// An old character becomes a Hero: the class spells it didn't get from cards
// (its starting spells, trained spells, spent talent points) are unlearned and
// each active one becomes an ability pick. Its old class's starting spells are
// gone already (the server teaches a class's starting spells at every login
// and never saves them), so they are counted from the old class's list.
static void ConvertToHero(Player* player, PlayerCards& cards, uint8 oldClass)
{
    uint32 picks = 0;
    if (oldClass == CLASS_WARRIOR)
        picks += 2;     // Heroic Strike and Battle Stance, which Heroes are no longer taught
    else if (oldClass)
        if (PlayerInfo const* info = sObjectMgr.GetPlayerInfo(player->GetRace(), oldClass))
            for (uint32 spellId : info->spell)
                if (SpellEntry const* spell = Spell(spellId))
                    if (!spell->IsPassiveSpell() && IsClassSpell(spellId) && !OwnsCardSpell(cards, spellId))
                        ++picks;

    std::vector<uint32> remove;
    for (auto const& itr : player->GetSpellMap())
    {
        if (itr.second.state == PLAYERSPELL_REMOVED || !itr.second.active)
            continue;
        if (OwnsCardSpell(cards, itr.first) || !IsClassSpell(itr.first))
            continue;
        remove.push_back(itr.first);
    }
    for (uint32 spellId : remove)
    {
        SpellEntry const* spell = Spell(spellId);
        if (spell && !spell->IsPassiveSpell())
            ++picks;
        player->RemoveSpell(spellId, false, false);
    }
    cards.abilityPicks += picks;
    std::ostringstream text;
    text << "WC~picked~You are a Hero now: no class, just cards." ;
    if (picks)
        text << " Your " << picks << " class spells became " << picks << " ability picks.";
    Send(player, text.str());
}

// Whether a spell hurts something: direct, weapon or periodic damage.
static bool IsAttackSpell(SpellEntry const* spell)
{
    for (uint32 i = 0; i < MAX_EFFECT_INDEX; ++i)
    {
        switch (spell->Effect[i])
        {
            case SPELL_EFFECT_SCHOOL_DAMAGE:
            case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL:
            case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE:
            case SPELL_EFFECT_WEAPON_DAMAGE:
            case SPELL_EFFECT_NORMALIZED_WEAPON_DMG:
                return true;
            case SPELL_EFFECT_APPLY_AURA:
                if (spell->EffectApplyAuraName[i] == SPELL_AURA_PERIODIC_DAMAGE)
                    return true;
                break;
            default:
                break;
        }
    }
    return false;
}

static bool IsTrackingSpell(SpellEntry const* spell)
{
    for (uint32 i = 0; i < MAX_EFFECT_INDEX; ++i)
        if (spell->EffectApplyAuraName[i] == SPELL_AURA_TRACK_CREATURES || spell->EffectApplyAuraName[i] == SPELL_AURA_TRACK_RESOURCES)
            return true;
    return false;
}

// A new Hero's first two cards: random low-level abilities, the first one an
// attack, neither a passive or a tracking spell.
static void DealStartingAbilities(Player* player, PlayerCards& cards, uint32 count)
{
    std::vector<Candidate> fresh, rankUps, attacks, active;
    AbilityCandidates(player, cards, {}, fresh, rankUps);
    for (Candidate const& candidate : fresh)
        if (SpellEntry const* spell = Spell(candidate.spellId))
            if (!spell->IsPassiveSpell() && !IsTrackingSpell(spell))
            {
                active.push_back(candidate);
                if (IsAttackSpell(spell))
                    attacks.push_back(candidate);
            }
    std::set<uint32> learned;
    for (uint32 i = 0; i < count; ++i)
    {
        std::vector<Candidate> const& pool = (i == 0 && !attacks.empty()) ? attacks : active;
        std::vector<bool> taken(pool.size(), false);
        for (size_t j = 0; j < pool.size(); ++j)
            taken[j] = learned.count(pool[j].cardId) != 0;
        int index = PickWeighted(pool, taken);
        if (index < 0)
            break;
        learned.insert(pool[index].cardId);
        LearnAbility(player, cards, pool[index].cardId, pool[index].spellId);
        cards.pendingLearn.push_back(pool[index].spellId);
    }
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
    bool fresh = false;

    if (std::unique_ptr<QueryResult> state = CharacterDatabase.PQuery(
            "SELECT `ability_picks`, `stat_picks`, `rerolls`, `banishes`, `xp_bank`, `bonus_picks`, `offer_kind`, `offer`, "
            "`talent_picks`, `ultimate_picks`, `respecs`, `team_picks`, `pack_common`, `pack_rare`, `pack_epic`, `bounties` "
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
        cards->talentPicks = f[8].GetUInt32();
        cards->ultimatePicks = f[9].GetUInt32();
        cards->respecs = f[10].GetUInt32();
        cards->teamPicks = f[11].GetUInt32();
        for (uint8 tier = 0; tier < PACK_TIERS; ++tier)
            cards->packPicks[tier] = f[12 + tier].GetUInt32();
        cards->bounties = f[15].GetUInt32();
        if (cards->offer.empty())
            cards->offerKind = OFFER_NONE;
    }
    else
    {
        // A character made before Wild Cards (or a fresh level 1): every
        // level it already has is a pick waiting.
        cards->abilityPicks = level > 1 ? level - 1 : 0;
        cards->statPicks = level / sSettings.statInterval;
        cards->talentPicks = level >= 10 ? level - 9 : 0;
        cards->ultimatePicks = (level >= 20) + (level >= 40) + (level >= 60);
        cards->rerolls = sSettings.rerollsAtStart + level / sSettings.rerollEvery;
        cards->banishes = sSettings.banishesAtStart + level / sSettings.banishEvery;
        fresh = true;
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

    if (std::unique_ptr<QueryResult> shrines = CharacterDatabase.PQuery(
            "SELECT `shrine` FROM `character_wildcards_shrines` WHERE `guid` = %u", guid))
    {
        do
            cards->shrines.insert(shrines->Fetch()[0].GetUInt32());
        while (shrines->NextRow());
    }

    cards->loaded = true;

    ApplyFriendlyFactions(player);

    if (HeroMode() && player->GetClass() == CLASS_WARRIOR)
    {
        EnsureHeroGear(player);
        if (std::unique_ptr<QueryResult> convert = CharacterDatabase.PQuery(
                "SELECT `old_class` FROM `character_wildcards_hero` WHERE `guid` = %u", guid))
        {
            ConvertToHero(player, *cards, convert->Fetch()[0].GetUInt8());
            CharacterDatabase.PExecute("DELETE FROM `character_wildcards_hero` WHERE `guid` = %u", guid);
        }
        else if (fresh && level == 1)
            DealStartingAbilities(player, *cards, 2);
    }
    else if (ClassRealm() && fresh && level == 1)
        DealStartingClassSpell(player, *cards);

    // The spells are the character's own; relearn any the spell book lost.
    for (auto const& itr : cards->abilities)
        if (!player->HasSpell(itr.second.spellId))
            player->LearnSpell(itr.second.spellId, false);

    // The saved health and mana were capped to the maximum without the stat
    // cards; someone who logged out full should come back full with them.
    bool fullHealth = player->GetHealth() >= player->GetMaxHealth();
    bool fullMana = player->GetPower(POWER_MANA) >= player->GetMaxPower(POWER_MANA);
    ApplyStats(player, *cards);
    ApplySets(player, *cards);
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
        "REPLACE INTO `character_wildcards_state` (`guid`, `ability_picks`, `stat_picks`, `talent_picks`, `ultimate_picks`, "
        "`team_picks`, `pack_common`, `pack_rare`, `pack_epic`, `rerolls`, `banishes`, "
        "`xp_bank`, `bonus_picks`, `respecs`, `bounties`, `offer_kind`, `offer`) "
        "VALUES (%u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, '%s')",
        guid, cards->abilityPicks, cards->statPicks, cards->talentPicks, cards->ultimatePicks,
        cards->teamPicks, cards->packPicks[0], cards->packPicks[1], cards->packPicks[2], cards->rerolls, cards->banishes,
        cards->xpBank, cards->bonusPicks, cards->respecs, cards->bounties, uint32(cards->offerKind), SerializeOffer(*cards).c_str());
}

void DeleteCharacter(uint32 lowGuid)
{
    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_shrines` WHERE `guid` = %u", lowGuid);
    CharacterDatabase.PExecute("DELETE FROM `character_wildcards_hero` WHERE `guid` = %u", lowGuid);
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
        if (level >= 10)
            ++cards->talentPicks;
        if (level == 20 || level == 40 || level == 60)
            ++cards->ultimatePicks;
        if (level % sSettings.rerollEvery == 0)
            ++cards->rerolls;
        if (level % sSettings.banishEvery == 0)
            ++cards->banishes;
    }

    ApplyStats(player, *cards);     // level-scaled stats (magic resistance)
    if (HeroMode() && player->GetClass() == CLASS_WARRIOR)
        EnsureHeroGear(player);

    // Team cards: everyone else in the group gets one per level gained.
    if (sSettings.teamCards && newLevel > oldLevel)
        if (Group* group = player->GetGroup())
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
            {
                Player* member = itr->getSource();
                if (!member || member == player || !member->IsInWorld())
                    continue;
                PlayerCards* theirs = Cards(member);
                if (!theirs || !theirs->loaded)
                    continue;
                theirs->teamPicks += newLevel - oldLevel;
                Send(member, std::string("WC~picked~") + player->GetName() + " reached level " + std::to_string(newLevel) + ": you get a team card!");
                if (theirs->offerKind == OFFER_NONE)
                {
                    DealNext(member, *theirs);
                    SendOffer(member, *theirs);
                }
                SendState(member, *theirs);
            }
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

    // World bosses (once in a while, near someone out in the world).
    if (cards->worldTimer > diff)
        cards->worldTimer -= diff;
    else
    {
        cards->worldTimer = 5000;
        TryChampion(player);
    }

    // Stat card and set auras, back after death or anything that removed them.
    if (cards->checkTimer > diff)
        cards->checkTimer -= diff;
    else
    {
        cards->checkTimer = 2000;
        if (player->IsAlive())
        {
            ApplyStats(player, *cards);
            ApplySets(player, *cards);
        }

    }

    if (ClassRealm())
        return;     // one resource per class: the game's own bar shows it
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
    // On the class realm every class keeps its own resource.
    return sSettings.enabled && !ClassRealm() && unit && unit->IsPlayer();
}

bool FriendlyFactions()
{
    return sSettings.friendlyFactions;
}

float GroupXpBonus(uint32 members)
{
    if (!sSettings.enabled || members < 2)
        return 1.0f;
    return 1.0f + float(sSettings.partyXpBonus) / 100.0f * float(std::min<uint32>(members, 10) - 1);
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
    float percent = std::max(0.0f, std::min(StatTotal(Cards(player), 42), 20.0f));
    // Class spells that heal you for part of the damage you deal keep the
    // percent in a dummy aura's amount (Bloodroar, Doom Crown).
    if (player && ClassRealm())
        for (Aura* aura : player->GetAurasByType(SPELL_AURA_DUMMY))
            if (aura->GetId() >= CLASS_SPELL_FIRST && aura->GetId() <= CLASS_SPELL_LAST)
                percent += std::max(0.0f, aura->GetModifier()->m_amount);
    return percent / 100.0f;
}

float CooldownReduction(Player const* player)
{
    return std::max(0.0f, std::min(StatTotal(Cards(player), 28), 50.0f)) / 100.0f;
}

bool TalentPointsOff()
{
    return sSettings.enabled && sSettings.talentCards;
}

// ============================================================================
// More picks from the host, the Card Reader, friend revive
// ============================================================================

bool AddKindPick(Player* target, std::string const& kind, uint32 count, std::string& result)
{
    PlayerCards* cards = Cards(target);
    if (!cards)
    {
        result = "That player has no cards loaded.";
        return false;
    }
    count = std::max<uint32>(1, std::min<uint32>(count, 100));
    if (kind == "talent")
        cards->talentPicks += count;
    else if (kind == "ultimate")
        cards->ultimatePicks += count;
    else if (kind == "team")
        cards->teamPicks += count;
    else if (kind == "pack")
        cards->packPicks[0] += count;
    else if (kind == "rarepack")
        cards->packPicks[1] += count;
    else if (kind == "epicpack")
        cards->packPicks[2] += count;
    else
        return AddPick(target, kind == "stat", count, result);
    DealNext(target, *cards);
    SendOffer(target, *cards);
    SendState(target, *cards);
    result = std::string("Gave ") + target->GetName() + " " + std::to_string(count) + " " + kind + " pick(s).";
    return true;
}

// ============================================================================
// Card Vendors and Sealed Card Packs
// ============================================================================
// A Card Vendor stands beside every Card Reader and sells Common, Rare and
// Epic Sealed Card Packs at prices that grow with the buyer's level. Packs
// can be traded and mailed; opening one deals four ability cards, at least
// one of the pack's rarity.

static uint32 const CARD_VENDOR_ENTRY = 990002;
static uint32 const SEALED_PACK_FIRST = 990310;     // Common, Rare, Epic
static char const* const PackTierNames[PACK_TIERS] = { "Common", "Rare", "Epic" };

static uint32 PackPrice(Player const* player, uint8 tier)
{
    static uint32 const Factor[PACK_TIERS] = { 2, 6, 20 };
    return SkipGold(player) * Factor[tier] + 500 * (tier + 1);
}

static bool NearVendor(Player* player)
{
    return player->FindNearestCreature(CARD_VENDOR_ENTRY, 15.0f) != nullptr;
}

bool ShowVendor(Player* player, std::string& error)
{
    if (!Cards(player) || !Cards(player)->loaded)
        return false;
    if (!NearVendor(player))
    {
        error = "Find a Card Vendor: there is one beside the Card Reader in every capital's inn.";
        return false;
    }
    Send(player, "WC~vendor~" + std::to_string(PackPrice(player, 0)) + "~" + std::to_string(PackPrice(player, 1)) + "~"
        + std::to_string(PackPrice(player, 2)));
    return true;
}

bool BuyPack(Player* player, uint32 tier, std::string& error)
{
    if (tier >= PACK_TIERS || !Cards(player) || !Cards(player)->loaded)
        return false;
    if (!NearVendor(player))
    {
        error = "Find a Card Vendor: there is one beside the Card Reader in every capital's inn.";
        return false;
    }
    uint32 price = PackPrice(player, uint8(tier));
    if (player->GetMoney() < price)
    {
        error = "You can't afford that pack.";
        return false;
    }
    if (!player->StoreNewItemInBestSlots(SEALED_PACK_FIRST + tier, 1))
    {
        error = "Your bags are full.";
        return false;
    }
    player->ModifyMoney(-int32(price));
    Send(player, std::string("WC~bought~") + PackTierNames[tier]);
    return true;
}

bool OpenCardPack(Player* player, Item* item)
{
    if (!sSettings.enabled || !player || !item)
        return false;
    uint32 entry = item->GetEntry();
    if (entry < SEALED_PACK_FIRST || entry >= SEALED_PACK_FIRST + PACK_TIERS)
        return false;
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return true;
    uint8 tier = uint8(entry - SEALED_PACK_FIRST);
    uint32 one = 1;
    player->DestroyItemCount(item, one, true);
    ++cards->packPicks[tier];
    Send(player, std::string("WC~picked~You open the ") + PackTierNames[tier] + " Sealed Card Pack...");
    if (cards->offerKind == OFFER_NONE)
    {
        DealNext(player, *cards);
        SendOffer(player, *cards);
    }
    SendState(player, *cards);
    return true;
}

static uint32 ReaderPrice(Player const* player, PlayerCards const& cards)
{
    uint32 level = player->GetLevel();
    return (1000 + level * level * 12) * (2 + cards.respecs) / 2;
}

static bool NearReader(Player* player)
{
    return player->FindNearestCreature(CARD_READER_ENTRY, 15.0f) != nullptr;
}

bool ShowReader(Player* player, std::string& error)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return false;
    if (!NearReader(player))
    {
        error = "Find a Card Reader: there is one in every capital's inn.";
        return false;
    }
    Send(player, "WC~reader~" + std::to_string(ReaderPrice(player, *cards)) + "~" + std::to_string(cards->respecs));
    return true;
}

bool Unlearn(Player* player, uint32 cardId, std::string& error)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return false;
    if (!NearReader(player))
    {
        error = "Find a Card Reader: there is one in every capital's inn.";
        return false;
    }
    AbilityTemplate const* ability = FindAbility(cardId);
    if (!ability || !cards->abilities.count(cardId))
    {
        error = "You don't have that card.";
        return false;
    }
    uint32 price = ReaderPrice(player, *cards);
    if (player->GetMoney() < price)
    {
        error = "The Card Reader asks " + std::to_string(price / 10000) + "g " + std::to_string(price / 100 % 100) + "s for that.";
        return false;
    }
    player->ModifyMoney(-int32(price));
    cards->abilities.erase(cardId);
    ForgetCard(player, *ability);
    ++cards->respecs;
    if (ability->talent)
        ++cards->talentPicks;
    else
        ++cards->abilityPicks;
    SpellEntry const* spell = Spell(ability->firstSpell);
    Send(player, std::string("WC~picked~The Card Reader takes back ") + Clean(spell ? spell->SpellName[0] : "the card")
         + ": you have a new " + (ability->talent ? "talent" : "ability") + " pick.");
    ApplySets(player, *cards);
    SendCards(player, *cards);
    DealNext(player, *cards);
    SendOffer(player, *cards);
    SendState(player, *cards);
    Send(player, "WC~reader~" + std::to_string(ReaderPrice(player, *cards)) + "~" + std::to_string(cards->respecs));
    return true;
}

// A friend standing over a dead player's body (or corpse) brings them back.
bool Revive(Player* player, std::string const& name, std::string& error)
{
    if (!sSettings.friendRevive)
    {
        error = "The host has friend revive turned off.";
        return false;
    }
    if (!player->IsAlive())
    {
        error = "You can't revive anyone while you're dead.";
        return false;
    }
    std::string wanted = name;
    if (!normalizePlayerName(wanted))
    {
        error = "Who? Type their name.";
        return false;
    }
    Player* target = ObjectAccessor::FindPlayerByName(wanted.c_str());
    if (!target || target == player || target->IsAlive())
    {
        error = "They aren't dead.";
        return false;
    }
    if (target->GetMapId() != player->GetMapId())
    {
        error = "You need to be where they died.";
        return false;
    }
    float distance = target->IsWithinDistInMap(player, 12.0f) ? 0.0f : 100.0f;
    if (Corpse* corpse = target->GetCorpse())
        if (corpse->GetMapId() == player->GetMapId() && player->IsWithinDist3d(corpse->GetPositionX(), corpse->GetPositionY(), corpse->GetPositionZ(), 12.0f))
            distance = 0.0f;
    if (distance > 0.0f)
    {
        error = "Stand next to their body to revive them.";
        return false;
    }
    if (player->IsInCombat())
    {
        error = "You can't revive anyone in combat.";
        return false;
    }
    // A ghost comes back at the corpse, where the friend is standing.
    if (target->GetCorpse() && !target->IsWithinDistInMap(player, 12.0f))
        target->TeleportTo(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetOrientation());
    target->ResurrectPlayer(0.5f);
    target->SpawnCorpseBones();
    ChatHandler(target).PSendSysMessage("|cff20ff20%s revived you.|r", player->GetName());
    ChatHandler(player).PSendSysMessage("|cff20ff20You revived %s.|r", target->GetName());
    return true;
}

// ============================================================================
// Dungeon scaling
// ============================================================================
// Dungeon creatures scale with the group: health and damage drop for a small
// group (a 5-player dungeon is 35% health and 55% damage for one player), then
// the host's difficulty multiplies both. Set when a creature spawns and again
// whenever it starts a fight, so it follows players joining and leaving.

static void ScaleCreature(Creature* creature)
{
    if (!sSettings.enabled || !creature || creature->IsPet() || creature->GetCharmerOrOwnerGuid())
        return;
    DungeonMap* map = dynamic_cast<DungeonMap*>(creature->FindMap());
    if (!map)
        return;

    float health = 1.0f, damage = 1.0f;
    if (sSettings.instanceScaling)
    {
        uint32 players = std::max<uint32>(1, map->GetPlayersCountExceptGMs());
        uint32 maxPlayers = std::max<uint32>(1, map->GetMaxPlayers());
        float ratio = std::min(1.0f, float(players) / float(maxPlayers));
        health = 0.35f + 0.65f * ratio;
        damage = 0.55f + 0.45f * ratio;
    }
    health *= float(sSettings.difficulty) / 100.0f;
    damage *= float(sSettings.difficulty) / 100.0f;

    float healthPct = std::round((health - 1.0f) * 100.0f);
    float damagePct = std::round((damage - 1.0f) * 100.0f);
    if (healthPct == creature->m_wildCardsHealthPct && damagePct == creature->m_wildCardsDamagePct)
        return;

    float percent = creature->GetMaxHealth() ? creature->GetHealthPercent() : 100.0f;
    if (creature->m_wildCardsHealthPct != 0.0f)
        creature->HandleStatModifier(UNIT_MOD_HEALTH, TOTAL_PCT, creature->m_wildCardsHealthPct, false);
    if (healthPct != 0.0f)
        creature->HandleStatModifier(UNIT_MOD_HEALTH, TOTAL_PCT, healthPct, true);
    creature->m_wildCardsHealthPct = healthPct;

    for (UnitMods mod : { UNIT_MOD_DAMAGE_MAINHAND, UNIT_MOD_DAMAGE_OFFHAND, UNIT_MOD_DAMAGE_RANGED })
    {
        if (creature->m_wildCardsDamagePct != 0.0f)
            creature->HandleStatModifier(mod, TOTAL_PCT, creature->m_wildCardsDamagePct, false);
        if (damagePct != 0.0f)
            creature->HandleStatModifier(mod, TOTAL_PCT, damagePct, true);
    }
    creature->m_wildCardsDamagePct = damagePct;

    if (creature->IsAlive())
        creature->SetHealthPercent(percent);
}

// ============================================================================
// World: Card Guardians, Card Shrines, Wild Card Champions
// ============================================================================
// Card Guardians: about 1 in 150 open-world creatures spawns bigger, tougher
// and glowing purple; whoever kills it gets a bonus card pick. Card Shrines
// stand beside every flight master and deal each character one card, once.
// Wild Card Champions: every 90 minutes a world boss appears near someone out
// in the world, and everyone who helps kill it gets two picks.

static uint32 const SPELL_GLOW_PURPLE = 22581;     // Glowy (Purple)
static uint32 const SPELL_GLOW_ORANGE = 22579;     // Glowy (Orange)
static uint32 const SHRINE_ENTRY = 990100;
static uint32 const CHAMPION_FIRST = 990010;       // six of them, by level
static uint32 const ChampionLevels[] = { 12, 22, 32, 42, 52, 60 };
static uint32 const CHAMPION_MINUTES_ALIVE = 30;

static std::mutex sWorldLock;
static std::set<ObjectGuid> sGuardians;
static time_t sNextChampionAt = 0;
static time_t sChampionUntil = 0;
static ObjectGuid sChampion;

static void GrantPick(Player* player, char const* why, uint32 ability, uint32 stat, uint32 talent)
{
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;
    cards->abilityPicks += ability;
    cards->statPicks += stat;
    if (player->GetLevel() >= 10)
        cards->talentPicks += talent;
    else
        cards->abilityPicks += talent;
    Send(player, std::string("WC~picked~") + why);
    if (cards->offerKind == OFFER_NONE)
    {
        DealNext(player, *cards);
        SendOffer(player, *cards);
    }
    SendState(player, *cards);
}

void OnQuestRewarded(Player* player, uint32 questId)
{
    if (!sSettings.enabled || !player)
        return;
    auto itr = sQuestPicks.find(questId);
    if (itr == sQuestPicks.end())
        return;
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return;
    QuestPick const& pick = itr->second;
    if (pick.kind == QUEST_PICK_BOUNTY)
    {
        ++cards->bounties;
        if (cards->bounties % 3 == 0)
            GrantPick(player, "Your third bounty: a card pick!", 1, 0, 0);
        else
        {
            uint32 left = 3 - cards->bounties % 3;
            Send(player, "WC~picked~Bounty done. " + std::to_string(left) + (left == 1 ? " more" : " more bounties") + " for a card pick.");
            SendState(player, *cards);
        }
        return;
    }
    GrantPick(player, pick.kind == QUEST_PICK_COURIER ? "The Card Master pays in cards: a card pick!"
                                                      : "A story's end, and a card for it: a card pick!",
        pick.ability, pick.stat, pick.talent);
}

static bool CanBeGuardian(Creature* creature)
{
    if (!sSettings.enabled || !sSettings.guardianChance)
        return false;
    Map* map = creature->FindMap();
    if (!map || (creature->GetMapId() != 0 && creature->GetMapId() != 1))
        return false;
    if (creature->IsPet() || creature->IsTemporarySummon() || creature->GetCharmerOrOwnerGuid())
        return false;
    CreatureInfo const* info = creature->GetCreatureInfo();
    if (!info || info->rank > 1 || info->npc_flags || creature->IsCivilian() || creature->GetLevel() < 5)
        return false;
    if (info->type == CREATURE_TYPE_CRITTER || info->type == CREATURE_TYPE_NOT_SPECIFIED || info->type == CREATURE_TYPE_TOTEM)
        return false;
    return creature->IsHostileToPlayers() || creature->IsNeutralToAll();
}

static void SetGuardian(Creature* creature, bool on)
{
    float const sign = on ? 1.0f : -1.0f;
    creature->HandleStatModifier(UNIT_MOD_HEALTH, TOTAL_PCT, 200.0f, on);
    for (UnitMods mod : { UNIT_MOD_DAMAGE_MAINHAND, UNIT_MOD_DAMAGE_OFFHAND, UNIT_MOD_DAMAGE_RANGED })
        creature->HandleStatModifier(mod, TOTAL_PCT, 50.0f, on);
    creature->SetObjectScale(on ? creature->GetObjectScale() * 1.35f : creature->GetObjectScale() / 1.35f);
    (void)sign;
    if (on)
    {
        creature->SetHealthPercent(100.0f);
        creature->CastSpell(creature, SPELL_GLOW_PURPLE, true);
    }
}

static void RollGuardian(Creature* creature)
{
    bool was = false;
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        was = sGuardians.erase(creature->GetObjectGuid()) != 0;
    }
    if (was)
        SetGuardian(creature, false);   // a respawn: roll again
    if (!CanBeGuardian(creature) || urand(1, sSettings.guardianChance) != 1)
        return;
    SetGuardian(creature, true);
    std::lock_guard<std::mutex> lock(sWorldLock);
    sGuardians.insert(creature->GetObjectGuid());
}

// Everyone near the kill: the tapping group's members (or the tapper), and for
// a champion everyone who stood within reach of it.
static std::vector<Player*> KillHelpers(Creature* creature, Player* tap, Group* group, float range, bool everyoneNear)
{
    std::vector<Player*> helpers;
    if (group)
    {
        for (GroupReference* itr = group->GetFirstMember(); itr; itr = itr->next())
            if (Player* member = itr->getSource())
                if (member->IsInMap(creature) && member->IsWithinDistInMap(creature, range))
                    helpers.push_back(member);
    }
    else if (tap && tap->IsInMap(creature))
        helpers.push_back(tap);
    if (everyoneNear)
    {
        Map::PlayerList const& players = creature->GetMap()->GetPlayers();
        for (auto itr = players.begin(); itr != players.end(); ++itr)
            if (Player* player = itr->getSource())
                if (player->IsWithinDistInMap(creature, range) && std::find(helpers.begin(), helpers.end(), player) == helpers.end())
                    helpers.push_back(player);
    }
    return helpers;
}

void OnCreatureKilled(Creature* creature, Player* tap, Group* group)
{
    if (!creature || !sSettings.enabled)
        return;
    bool guardian = false, champion = false;
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        guardian = sGuardians.erase(creature->GetObjectGuid()) != 0;
        if (creature->GetObjectGuid() == sChampion)
        {
            champion = true;
            sChampion.Clear();
            sChampionUntil = 0;
        }
    }
    // An affixed monster: a Wild Card Pack now and then (1 in 12, 1 in 6 with two affixes).
    if (uint32 affixes = creature->m_wildCardsAffixes & 0x3F)
    {
        bool two = (affixes & (affixes - 1)) != 0;
        if (tap && tap->IsInMap(creature) && urand(1, two ? 6 : 12) == 1)
            GivePack(tap);
    }
    if (guardian)
        for (Player* player : KillHelpers(creature, tap, group, 100.0f, false))
        {
            GrantPick(player, "You defeated a Card Guardian: a bonus card pick!", 1, 0, 0);
            if (urand(1, 3) == 1)
                GivePack(player);
        }
    if (champion)
    {
        std::vector<Player*> helpers = KillHelpers(creature, tap, group, 80.0f, true);
        for (Player* player : helpers)
        {
            GrantPick(player, "The Wild Card Champion falls: two card picks and a Wild Card Pack!", 1, 1, 0);
            GivePack(player);
        }
        std::string who = tap ? tap->GetName() : "Heroes";
        std::string text = "|cffff8000The Wild Card Champion was defeated by " + who
            + (helpers.size() > 1 ? " and friends" : "") + "!|r";
        sWorld.SendGlobalText(text.c_str(), nullptr);
    }
}

bool OnGameObjectUse(Player* player, GameObject* object)
{
    if (!player || !object || object->GetEntry() != SHRINE_ENTRY)
        return false;
    PlayerCards* cards = Cards(player);
    if (!cards || !cards->loaded)
        return true;
    uint32 shrine = object->GetGUIDLow();
    if (cards->shrines.count(shrine))
    {
        Send(player, "WC~err~You have drawn from this shrine already. Find another!");
        return true;
    }
    cards->shrines.insert(shrine);
    CharacterDatabase.PExecute("REPLACE INTO `character_wildcards_shrines` (`guid`, `shrine`) VALUES (%u, %u)", player->GetGUIDLow(), shrine);
    uint32 roll = urand(1, 100);
    if (roll <= 45)
        GrantPick(player, "The Card Shrine deals you a stat card!", 0, 1, 0);
    else if (roll <= 85)
        GrantPick(player, "The Card Shrine deals you an ability card!", 1, 0, 0);
    else
        GrantPick(player, "The Card Shrine deals you a talent card!", 0, 0, 1);
    return true;
}

void TryChampion(Player* player)
{
    if (!sSettings.enabled || !sSettings.championMinutes)
        return;
    time_t now = time(nullptr);
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        if (!sNextChampionAt)
            sNextChampionAt = now + time_t(sSettings.championMinutes) * 60;
        if (sChampionUntil && now > sChampionUntil)
        {
            sChampion.Clear();      // it went home
            sChampionUntil = 0;
        }
        if (now < sNextChampionAt || !sChampion.IsEmpty())
            return;
    }
    // Someone out in the world, not in town, a fight or a flight.
    if (player->GetLevel() < 10 || !player->IsAlive() || player->IsInCombat() || player->IsTaxiFlying()
        || (player->GetMapId() != 0 && player->GetMapId() != 1) || player->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING))
        return;
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        if (now < sNextChampionAt || !sChampion.IsEmpty())
            return;
        sNextChampionAt = now + time_t(sSettings.championMinutes) * 60;
    }

    uint32 tier = 0;
    for (uint32 i = 0; i < 6; ++i)
        if (ChampionLevels[i] <= player->GetLevel() + 3)
            tier = i;
    float x, y, z;
    player->GetNearPoint(player, x, y, z, 2.0f, 40.0f, frand(0.0f, float(2 * M_PI)));
    Creature* champion = player->SummonCreature(CHAMPION_FIRST + tier, x, y, z, player->GetAngle(x, y) + float(M_PI),
        TEMPSUMMON_TIMED_OR_DEAD_DESPAWN, CHAMPION_MINUTES_ALIVE * 60 * 1000, true);
    if (!champion)
        return;
    champion->CastSpell(champion, SPELL_GLOW_ORANGE, true);
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        sChampion = champion->GetObjectGuid();
        sChampionUntil = now + CHAMPION_MINUTES_ALIVE * 60;
    }
    std::string zone = "the world";
    if (AreaEntry const* area = sAreaStorage.LookupEntry<AreaEntry>(player->GetZoneId()))
        if (area->Name)
            zone = area->Name;
    std::string text = "|cffff8000A Wild Card Champion has appeared in " + zone + " near " + player->GetName()
        + "! Defeat it within 30 minutes for two card picks each.|r";
    sWorld.SendGlobalText(text.c_str(), nullptr);
}

// ============================================================================
// Wild Card Packs: real gear for the opener's level
// ============================================================================
// Creatures drop a Wild Card Pack now and then (and Champions and Guardians
// hand them out). Opening one fills its loot with two or three random pieces
// of the game's own gear, greens mostly, now and then a blue, rarely an epic,
// that the opener can use at their level now.

static uint32 const WILD_CARD_PACK = 990300;

// Gear a Hero can use, by required level (1-60) and quality (0 green, 1 blue, 2 epic).
static std::vector<uint32> sPackGear[61][3];

static bool IsPackGear(ItemPrototype const& proto)
{
    if (proto.Class != ITEM_CLASS_WEAPON && proto.Class != ITEM_CLASS_ARMOR)
        return false;
    if (proto.Quality < ITEM_QUALITY_UNCOMMON || proto.Quality > ITEM_QUALITY_EPIC)
        return false;
    if (proto.RequiredLevel < 1 || proto.RequiredLevel > 60 || !proto.ItemLevel)
        return false;
    if (proto.InventoryType == INVTYPE_NON_EQUIP || proto.InventoryType == INVTYPE_BODY || proto.InventoryType == INVTYPE_TABARD
        || proto.InventoryType == INVTYPE_AMMO || proto.InventoryType == INVTYPE_QUIVER || proto.InventoryType == INVTYPE_BAG)
        return false;
    if (proto.Class == ITEM_CLASS_WEAPON && (proto.SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE || proto.SubClass == ITEM_SUBCLASS_WEAPON_MISC
        || proto.SubClass == ITEM_SUBCLASS_WEAPON_EXOTIC || proto.SubClass == ITEM_SUBCLASS_WEAPON_EXOTIC2 || proto.SubClass == ITEM_SUBCLASS_WEAPON_SPEAR))
        return false;
    if (proto.Class == ITEM_CLASS_ARMOR && (proto.SubClass == ITEM_SUBCLASS_ARMOR_BUCKLER || proto.SubClass == ITEM_SUBCLASS_ARMOR_LIBRAM
        || proto.SubClass == ITEM_SUBCLASS_ARMOR_IDOL || proto.SubClass == ITEM_SUBCLASS_ARMOR_TOTEM))
        return false;
    // Heroes are warriors underneath: no other class's set pieces.
    if (proto.AllowableClass != uint32(-1) && !(proto.AllowableClass & 1))
        return false;
    if (proto.StartQuest || proto.Duration || proto.Area || proto.HasExtraFlag(ITEM_EXTRA_NOT_OBTAINABLE) || proto.Bonding == BIND_QUEST_ITEM)
        return false;
    std::string name = proto.Name1 ? proto.Name1 : "";
    for (char const* word : { "Monster", "Test", "test", "Deprecated", "OLD", "[PH]", "QA", "DEBUG", "Unused" })
        if (name.find(word) != std::string::npos)
            return false;
    return !name.empty();
}

std::vector<uint32> const& PackGear(uint32 level, uint32 quality)
{
    static std::vector<uint32> const none;
    if (level > 60 || quality > 2)
        return none;
    return sPackGear[level][quality];
}

static void LoadPackGear()
{
    for (auto& level : sPackGear)
        for (auto& quality : level)
            quality.clear();
    uint32 count = 0;
    for (auto const& itr : sObjectMgr.GetItemPrototypeMap())
    {
        ItemPrototype const& proto = itr.second;
        if (!IsPackGear(proto))
            continue;
        sPackGear[proto.RequiredLevel][proto.Quality - ITEM_QUALITY_UNCOMMON].push_back(itr.first);
        ++count;
    }
    sLog.Out(LOG_BASIC, LOG_LVL_MINIMAL, ">> Wild Cards: %u pieces of gear can come out of Wild Card Packs.", count);
}

// A random piece the player can use now (required level within 5 of theirs).
static uint32 RandomPackPiece(Player const* player, std::set<uint32> const& slotsTaken, std::set<uint32>& slots)
{
    uint32 level = std::max<uint32>(1, std::min<uint32>(player->GetLevel(), 60));
    uint32 roll = urand(1, 100);
    int quality = roll <= 4 ? 2 : (roll <= 28 ? 1 : 0);
    for (int q = quality; q >= 0; --q)
    {
        for (uint32 spread = 5; spread <= 15; spread += 5)
        {
            std::vector<uint32> candidates;
            uint32 low = level > spread ? level - spread : 1;
            for (uint32 l = low; l <= level; ++l)
                for (uint32 entry : sPackGear[l][q])
                {
                    ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
                    if (!proto || slotsTaken.count(proto->InventoryType))
                        continue;
                    if (proto->AllowableRace != uint32(-1) && !(proto->AllowableRace & player->GetRaceMask()))
                        continue;
                    candidates.push_back(entry);
                }
            if (!candidates.empty())
            {
                uint32 entry = candidates[urand(0, candidates.size() - 1)];
                if (ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry))
                    slots.insert(proto->InventoryType);
                return entry;
            }
        }
    }
    return 0;
}

bool FillPackLoot(uint32 itemEntry, Loot& loot, Player* player)
{
    if (itemEntry != WILD_CARD_PACK || !player)
        return false;
    loot.clear();
    uint32 count = urand(1, 100) <= 40 ? 3 : 2;
    std::set<uint32> slots;
    for (uint32 i = 0; i < count; ++i)
    {
        std::set<uint32> taken = slots;
        if (uint32 entry = RandomPackPiece(player, taken, slots))
            loot.AddItem(LootStoreItem(entry, 100.0f, 0, 0, 1, 1));
    }
    return true;
}

static void GivePack(Player* player)
{
    if (!player->StoreNewItemInBestSlots(WILD_CARD_PACK, 1))
        Send(player, "WC~err~Your bags are full: no room for the Wild Card Pack.");
}

// The host's "a world boss now" (.wc champion): near them, whatever the timer.
bool SummonChampion(Player* player, std::string& result)
{
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        sNextChampionAt = 1;    // due now
        sChampion.Clear();
        sChampionUntil = 0;
    }
    bool resting = player->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
    if (resting)
        player->RemoveFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
    bool combat = player->IsInCombat();
    if (combat || player->GetLevel() < 10 || (player->GetMapId() != 0 && player->GetMapId() != 1))
    {
        result = "Stand out in the world (Eastern Kingdoms or Kalimdor), level 10 or more and out of combat.";
        if (resting)
            player->SetFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
        return false;
    }
    TryChampion(player);
    if (resting)
        player->SetFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING);
    std::lock_guard<std::mutex> lock(sWorldLock);
    result = sChampion.IsEmpty() ? "The Champion couldn't appear here." : "A Wild Card Champion appears!";
    return !sChampion.IsEmpty();
}

// ============================================================================
// Monster affixes
// ============================================================================
// About 1 in 8 open-world monsters spawns with an affix, and from level 30 a
// quarter of those have two. Each affix is a visible aura (migration
// 20261201100000, also in the client's spell list), so its buff icon and
// tooltip say what it does; the addon writes the names under the target's
// name. Affixed monsters give 50% more XP (75% with two) and more packs.

enum AffixBits : uint32
{
    AFFIX_MOLTEN   = 0x01,
    AFFIX_VAMPIRIC = 0x02,
    AFFIX_SWIFT    = 0x04,
    AFFIX_SHIELDED = 0x08,
    AFFIX_FRENZIED = 0x10,
    AFFIX_ARMORED  = 0x20,
};

enum AffixSpells : uint32
{
    SPELL_AFFIX_MOLTEN   = 60301,   // burns attackers (damage shield)
    SPELL_AFFIX_VAMPIRIC = 60302,   // marker: melee hits heal it (OnCreatureHit)
    SPELL_AFFIX_SWIFT    = 60303,   // run and attack speed
    SPELL_AFFIX_SHIELDED = 60304,   // marker: a shield when the fight starts and at half health
    SPELL_AFFIX_FRENZIED = 60305,   // marker: a frenzy below 30% health
    SPELL_AFFIX_ARMORED  = 60306,   // less damage taken, more armor
    SPELL_AFFIX_SHIELD   = 60307,   // Shielded's absorb
    SPELL_AFFIX_FRENZY   = 60308,   // Frenzied's frenzy
};

struct Affix
{
    uint32 bit;
    uint32 spell;
    uint32 minLevel;
};

static Affix const AffixList[] =
{
    { AFFIX_MOLTEN,   SPELL_AFFIX_MOLTEN,    8 },
    { AFFIX_VAMPIRIC, SPELL_AFFIX_VAMPIRIC,  5 },
    { AFFIX_SWIFT,    SPELL_AFFIX_SWIFT,     5 },
    { AFFIX_SHIELDED, SPELL_AFFIX_SHIELDED, 10 },
    { AFFIX_FRENZIED, SPELL_AFFIX_FRENZIED,  5 },
    { AFFIX_ARMORED,  SPELL_AFFIX_ARMORED,   5 },
};

static std::atomic<uint32> sAffixRolls{ 0 };      // monsters that could have had an affix, since start
static std::atomic<uint32> sAffixed{ 0 };         // ... and did

static char const* const AffixNames[] = { "molten", "vampiric", "swift", "shielded", "frenzied", "armored" };

static bool CanHaveAffix(Creature* creature)
{
    if (!sSettings.enabled || !sSettings.affixChance)
        return false;
    if (creature->GetMapId() != 0 && creature->GetMapId() != 1)
        return false;
    if (creature->IsPet() || creature->IsTemporarySummon() || creature->GetCharmerOrOwnerGuid())
        return false;
    CreatureInfo const* info = creature->GetCreatureInfo();
    if (!info || info->rank > 1 || info->npc_flags || creature->IsCivilian() || creature->GetLevel() < 5)
        return false;
    if (info->type == CREATURE_TYPE_CRITTER || info->type == CREATURE_TYPE_NOT_SPECIFIED || info->type == CREATURE_TYPE_TOTEM)
        return false;
    return creature->IsHostileToPlayers() || creature->IsNeutralToAll();
}

static void RollAffixes(Creature* creature)
{
    // A respawn starts clean: auras are gone, and the roll is new.
    if (creature->m_wildCardsAffixes)
        creature->RemoveFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_AURAS_VISIBLE);
    creature->m_wildCardsAffixes = 0;
    creature->m_wildCardsXpMult = 1.0f;
    creature->m_wildCardsEnraged = false;
    if (!CanHaveAffix(creature))
        return;
    ++sAffixRolls;
    if (urand(1, sSettings.affixChance) != 1)
        return;
    ++sAffixed;
    {
        std::lock_guard<std::mutex> lock(sWorldLock);
        if (sGuardians.count(creature->GetObjectGuid()))
            return;                     // a Card Guardian is special enough
    }

    std::vector<Affix const*> choices;
    for (Affix const& affix : AffixList)
        if (creature->GetLevel() >= affix.minLevel)
            choices.push_back(&affix);
    uint32 count = (creature->GetLevel() >= 30 && urand(1, 4) == 1) ? 2 : 1;
    for (uint32 i = 0; i < count && !choices.empty(); ++i)
    {
        size_t index = urand(0, choices.size() - 1);
        Affix const* affix = choices[index];
        choices.erase(choices.begin() + index);
        creature->m_wildCardsAffixes |= affix->bit;
        creature->CastSpell(creature, affix->spell, true);
    }
    creature->m_wildCardsXpMult = count > 1 ? 1.75f : 1.5f;
    creature->SetFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_AURAS_VISIBLE);   // enemies' buffs show only with this (as Detect Magic sets)
}

bool ForceAffix(Creature* creature, std::string const& name, std::string& result)
{
    std::string wanted = name;
    std::transform(wanted.begin(), wanted.end(), wanted.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    while (!wanted.empty() && wanted.back() == ' ')
        wanted.pop_back();
    if (wanted.empty())
    {
        result = std::to_string(sAffixed.load()) + " of " + std::to_string(sAffixRolls.load())
            + " monsters spawned since the server started have an affix (1 in " + std::to_string(sSettings.affixChance) + ").";
        return true;
    }
    if (!creature || !creature->IsAlive() || creature->IsPet())
    {
        result = "Target a monster first.";
        return false;
    }
    for (size_t i = 0; i < sizeof(AffixList) / sizeof(AffixList[0]); ++i)
        if (wanted == AffixNames[i])
        {
            Affix const& affix = AffixList[i];
            if (!(creature->m_wildCardsAffixes & affix.bit))
            {
                creature->m_wildCardsAffixes |= affix.bit;
                creature->CastSpell(creature, affix.spell, true);
                uint32 count = 0;
                for (Affix const& other : AffixList)
                    count += (creature->m_wildCardsAffixes & other.bit) ? 1 : 0;
                creature->m_wildCardsXpMult = count > 1 ? 1.75f : 1.5f;
                creature->SetFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_AURAS_VISIBLE);
            }
            result = std::string(creature->GetName()) + " is now " + AffixNames[i] + ".";
            return true;
        }
    result = "Affixes: molten, vampiric, swift, shielded, frenzied, armored.";
    return false;
}

void OnCreatureHit(Creature* attacker, uint32 damage)
{
    if (!(attacker->m_wildCardsAffixes & AFFIX_VAMPIRIC) || !damage)
        return;
    attacker->ModifyHealth(int32(std::max<uint32>(damage * 3 / 10, 1)));
}

void OnCreatureDamaged(Creature* victim)
{
    uint32 affixes = victim->m_wildCardsAffixes;
    if (!affixes || !victim->IsAlive())
        return;
    float health = victim->GetHealthPercent();
    if ((affixes & AFFIX_FRENZIED) && !victim->m_wildCardsEnraged && health < 30.0f)
    {
        victim->m_wildCardsEnraged = true;
        victim->CastSpell(victim, SPELL_AFFIX_FRENZY, true);
        victim->MonsterTextEmote("%s flies into a frenzy!", nullptr);
    }
    // The second shield, at half health (the first came when the fight began).
    if ((affixes & AFFIX_SHIELDED) && health < 50.0f && !(victim->m_wildCardsAffixes & 0x80000000))
    {
        victim->m_wildCardsAffixes |= 0x80000000;
        victim->CastSpell(victim, SPELL_AFFIX_SHIELD, true);
    }
}

// ============================================================================
// Wild Card abilities: elemental combos and summons
// ============================================================================

enum ComboSpells : uint32
{
    SPELL_SHATTER_LANCE  = 60226,   // double damage to frozen or rooted targets
    SPELL_IGNITE_BURST   = 60227,   // +75% against a target taking fire damage over time
    SPELL_OVERLOAD       = 60228,   // +75%: nature damage over time (poisons, stings)
    SPELL_SHADOW_REND    = 60229,   // +75%: shadow damage over time
    SPELL_ARCANE_RUPTURE = 60230,   // +75%: arcane damage over time (Moonfire)
};

static bool HasDamageOverTime(Unit const* target, uint32 school)
{
    for (Aura const* aura : target->GetAurasByType(SPELL_AURA_PERIODIC_DAMAGE))
        if (aura->GetSpellProto() && aura->GetSpellProto()->School == school)
            return true;
    return false;
}

float ComboMultiplier(Unit const* target, uint32 spellId)
{
    if (!sSettings.enabled || !target || spellId < SPELL_SHATTER_LANCE || spellId > SPELL_ARCANE_RUPTURE)
        return 0.0f;
    switch (spellId)
    {
        case SPELL_SHATTER_LANCE:
            return (target->IsFrozen() || target->HasAuraType(SPELL_AURA_MOD_ROOT)) ? 2.0f : 0.0f;
        case SPELL_IGNITE_BURST:
            return HasDamageOverTime(target, SPELL_SCHOOL_FIRE) ? 1.75f : 0.0f;
        case SPELL_OVERLOAD:
            return HasDamageOverTime(target, SPELL_SCHOOL_NATURE) ? 1.75f : 0.0f;
        case SPELL_SHADOW_REND:
            return HasDamageOverTime(target, SPELL_SCHOOL_SHADOW) ? 1.75f : 0.0f;
        case SPELL_ARCANE_RUPTURE:
            return HasDamageOverTime(target, SPELL_SCHOOL_ARCANE) ? 1.75f : 0.0f;
    }
    return 0.0f;
}

uint32 SummonLevel(Unit const* caster, uint32 spellId)
{
    if (!sSettings.enabled || !caster || !caster->IsPlayer())
        return 0;
    if ((spellId < 60200 || spellId >= 60300) && (spellId < CLASS_SPELL_FIRST || spellId > CLASS_SPELL_LAST))
        return 0;
    return caster->GetLevel();
}

void OnCreatureCreated(Creature* creature)
{
    // A respawn's SelectLevel set the base values again: take the old
    // scaling off and put the current one on, so the totals are recomputed.
    if (!creature)
        return;
    if (creature->m_wildCardsHealthPct != 0.0f)
        creature->HandleStatModifier(UNIT_MOD_HEALTH, TOTAL_PCT, creature->m_wildCardsHealthPct, false);
    if (creature->m_wildCardsDamagePct != 0.0f)
        for (UnitMods mod : { UNIT_MOD_DAMAGE_MAINHAND, UNIT_MOD_DAMAGE_OFFHAND, UNIT_MOD_DAMAGE_RANGED })
            creature->HandleStatModifier(mod, TOTAL_PCT, creature->m_wildCardsDamagePct, false);
    creature->m_wildCardsHealthPct = 0.0f;
    creature->m_wildCardsDamagePct = 0.0f;
    ScaleCreature(creature);
    RollGuardian(creature);
    RollAffixes(creature);
}

void OnCreatureCombat(Creature* creature)
{
    ScaleCreature(creature);
    if (creature->m_wildCardsAffixes & AFFIX_SHIELDED)
    {
        // A fresh fight: a shield now, and the half-health one may come again.
        creature->m_wildCardsAffixes &= ~0x80000000u;
        creature->m_wildCardsEnraged = false;
        creature->RemoveAurasDueToSpell(SPELL_AFFIX_FRENZY);
        creature->CastSpell(creature, SPELL_AFFIX_SHIELD, true);
    }
    else if (creature->m_wildCardsAffixes & AFFIX_FRENZIED)
    {
        creature->m_wildCardsEnraged = false;
        creature->RemoveAurasDueToSpell(SPELL_AFFIX_FRENZY);
    }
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
    Send(player, "WC~me~" + std::to_string(uint32(player->GetSession()->GetSecurity())) + "~" + (role ? role : "")
        + "~" + (role ? CoHostTabs(player->GetSession()) : std::string()));
    if (ClassRealm())
        Send(player, "WC~realm~classes");
    SendStaff(player);
    SendCards(player, *cards);
    SendStats(player, *cards);
    SendState(player, *cards);
    SendOffer(player, *cards);
    cards->powerSent = false;   // resend the bars too
    // Spells learned before the addon listened (a new Hero's starting
    // abilities) go onto the bar now.
    for (uint32 spellId : cards->pendingLearn)
        if (SpellEntry const* spell = Spell(spellId))
            Send(player, "WC~learn~" + std::to_string(spellId) + "~" + Clean(spell->SpellName[0]));
    cards->pendingLearn.clear();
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
    if (option.kind == OFFER_ABILITY || option.kind == OFFER_TALENT)
    {
        AbilityTemplate const* ability = FindAbility(option.id);
        SpellEntry const* spell = Spell(option.spellId);
        if (!ability || !spell)
        {
            error = "That card no longer exists.";
            return false;
        }
        std::vector<uint32> const* ranks = TalentRanks(option.id);
        bool rankUp = ranks ? TalentRankKnown(player, *ranks) != 0 : KnownRank(player, ability->firstSpell) != 0;
        LearnAbility(player, *cards, option.id, option.spellId);
        if (!rankUp && !spell->IsPassiveSpell())
            Send(player, "WC~learn~" + std::to_string(option.spellId) + "~" + Clean(spell->SpellName[0]));
        std::ostringstream text;
        text << "WC~picked~" << (rankUp ? "Ranked up " : "Learned ") << (ranks ? "talent " : "") << Clean(spell->SpellName[0])
             << " (Rank " << CardRankOf(option.id, option.spellId);
        if (ranks)
            text << "/" << ranks->size();
        text << ")";
        Send(player, text.str());
        // An evolution fuses its two cards into this one: they go, and the
        // pick spent on the second comes back.
        auto evolution = sEvolutions.find(option.id);
        if (evolution != sEvolutions.end())
        {
            std::string fused;
            for (uint32 part : { evolution->second.first, evolution->second.second })
                if (AbilityTemplate const* component = FindAbility(part))
                {
                    if (SpellEntry const* partSpell = Spell(component->firstSpell))
                        fused += (fused.empty() ? "" : " and ") + Clean(partSpell->SpellName[0]);
                    cards->abilities.erase(part);
                    ForgetCard(player, *component);
                }
            ++cards->abilityPicks;
            Send(player, "WC~picked~" + fused + " fused into " + Clean(spell->SpellName[0]) + "! You get a card pick back.");
        }
        ApplySets(player, *cards);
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
    bool dealt = false;
    if (cards->offerKind == OFFER_ABILITY)
        dealt = DealAbilityOffer(player, *cards);
    else if (cards->offerKind == OFFER_TALENT)
        dealt = DealTalentOffer(player, *cards);
    else if (cards->offerKind == OFFER_ULTIMATE)
        dealt = DealUltimateOffer(player, *cards);
    else if (cards->offerKind == OFFER_TEAM)
        dealt = DealTeamOffer(player, *cards);
    else if (cards->offerKind >= OFFER_PACK_COMMON && cards->offerKind <= OFFER_PACK_EPIC)
        dealt = DealPackOffer(player, *cards, cards->offerKind - OFFER_PACK_COMMON);
    if (!dealt)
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
    if (cards->offerKind == OFFER_STAT)
    {
        error = "Stat cards can't be banished.";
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
    std::vector<uint32> const* banishedRanks = TalentRanks(option.id);
    if (ability && (banishedRanks ? TalentRankKnown(player, *banishedRanks) : KnownRank(player, ability->firstSpell)))
    {
        error = "You can't banish a card you already have.";
        return false;
    }

    --cards->banishes;
    cards->banished.insert(option.id);

    // Replace that one card with a new one not already on the table.
    std::set<uint32> onTable;
    for (Option const& other : cards->offer)
        onTable.insert(other.id);
    std::vector<Candidate> fresh, rankUps;
    if (cards->offerKind == OFFER_TALENT)
        TalentCandidates(player, *cards, onTable, 0, 0, fresh);
    else
    {
        AbilityCandidates(player, *cards, onTable, fresh, rankUps);
        fresh.insert(fresh.end(), rankUps.begin(), rankUps.end());
    }
    std::vector<bool> taken(fresh.size(), false);
    int replacement = PickWeighted(fresh, taken);
    if (replacement >= 0)
    {
        cards->offer[index - 1] = AbilityOption(fresh[replacement]);
        if (cards->offerKind == OFFER_ULTIMATE)
            cards->offer[index - 1].rarity = RARITY_LEGENDARY;
    }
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
    uint32 spellId = 0;
    if (std::vector<uint32> const* ranks = TalentRanks(ability->cardId))
        spellId = (*ranks)[std::min<uint32>(TalentRankKnown(target, *ranks), ranks->size() - 1)];
    else
        spellId = BestRankFor(ability->firstSpell, target->GetLevel());
    if (!spellId)
        spellId = ability->firstSpell;
    LearnAbility(target, *cards, ability->cardId, spellId);
    SpellEntry const* spell = Spell(spellId);
    result = std::string("Gave ") + target->GetName() + " " + (spell ? spell->SpellName[0] : "?") + " (Rank " + std::to_string(CardRankOf(ability->cardId, spellId)) + ").";
    ApplySets(target, *cards);
    SendCards(target, *cards);
    return true;
}

// Removes every rank of a card's spell from the player.
static void ForgetCard(Player* player, AbilityTemplate const& ability)
{
    if (std::vector<uint32> const* ranks = TalentRanks(ability.cardId))
    {
        for (uint32 rank : *ranks)
            if (player->HasSpell(rank))
                player->RemoveSpell(rank, false, false);
        return;
    }
    uint32 guard = 0;
    for (uint32 spell = ability.firstSpell; spell && guard < 32; spell = NextRank(spell), ++guard)
        if (player->HasSpell(spell))
            player->RemoveSpell(spell, false, false);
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
    ForgetCard(target, *ability);
    ApplySets(target, *cards);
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
    // (`.wc deal talent|ultimate` pass through AddKindPick below.)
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
        if (AbilityTemplate const* ability = FindAbility(itr.first))
            ForgetCard(target, *ability);
    cards->abilities.clear();
    cards->stats.clear();
    cards->statCards.clear();
    cards->banished.clear();
    ApplyStats(target, *cards);
    ApplySets(target, *cards);

    uint32 level = target->GetLevel();
    cards->abilityPicks = level > 1 ? level - 1 : 0;
    cards->statPicks = level / sSettings.statInterval;
    cards->talentPicks = level >= 10 ? level - 9 : 0;
    cards->ultimatePicks = (level >= 20) + (level >= 40) + (level >= 60);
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
        << cards->banished.size() << " banished. Waiting: " << cards->abilityPicks << " ability / " << cards->talentPicks << " talent / "
        << cards->ultimatePicks << " ultimate / " << cards->statPicks << " stat picks. Rerolls " << cards->rerolls << ", banishes "
        << cards->banishes << ".";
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
    else if (key == "hero")
    {
        if (ClassRealm())
        {
            result = "This is the class realm: characters always have their class here.";
            return false;
        }
        sSettings.heroMode = number != 0.0;
        saved = sSettings.heroMode ? "1" : "0";
        result = sSettings.heroMode ? "New characters are Heroes: no classes, just cards." : "New characters pick a class again.";
    }
    else if (key == "guardians")
    {
        sSettings.guardianChance = std::min<uint32>(uint32(std::max(0.0, number)), 10000);
        saved = std::to_string(sSettings.guardianChance);
        result = sSettings.guardianChance ? "1 in " + saved + " creatures out in the world is a Card Guardian." : "No more Card Guardians.";
    }
    else if (key == "champions")
    {
        sSettings.championMinutes = std::min<uint32>(uint32(std::max(0.0, number)), 1440);
        saved = std::to_string(sSettings.championMinutes);
        {
            std::lock_guard<std::mutex> lock(sWorldLock);
            sNextChampionAt = sSettings.championMinutes ? time(nullptr) + time_t(sSettings.championMinutes) * 60 : 0;
        }
        result = sSettings.championMinutes ? "A Wild Card Champion appears every " + saved + " minutes." : "No more Wild Card Champions.";
    }
    else if (key == "talents")
    {
        sSettings.talentCards = number != 0.0;
        saved = sSettings.talentCards ? "1" : "0";
        result = sSettings.talentCards ? "Talent cards are dealt from level 10." : "No more talent cards: their picks become stat picks.";
    }
    else if (key == "revive")
    {
        sSettings.friendRevive = number != 0.0;
        saved = sSettings.friendRevive ? "1" : "0";
        result = sSettings.friendRevive ? "Friends can revive each other." : "Friend revive is off: death works as in the classic game.";
    }
    else if (key == "scaling")
    {
        sSettings.instanceScaling = number != 0.0;
        saved = sSettings.instanceScaling ? "1" : "0";
        result = sSettings.instanceScaling ? "Dungeons scale to the size of your group." : "Dungeons are their classic size again.";
    }
    else if (key == "team")
    {
        sSettings.teamCards = number != 0.0;
        saved = sSettings.teamCards ? "1" : "0";
        result = sSettings.teamCards ? "A party member's level up deals the rest of the group a team card." : "No more team cards.";
    }
    else if (key == "partyxp")
    {
        sSettings.partyXpBonus = std::min<uint32>(uint32(std::max(0.0, number)), 100);
        saved = std::to_string(sSettings.partyXpBonus);
        result = "Groups get " + saved + "% more kill experience per extra member.";
    }
    else if (key == "affixes")
    {
        sSettings.affixChance = std::min<uint32>(uint32(std::max(0.0, number)), 1000);
        saved = std::to_string(sSettings.affixChance);
        result = sSettings.affixChance ? "1 in " + saved + " creatures out in the world has an affix (from their next spawn)." : "No more affixes (from each creature's next spawn).";
    }
    else if (key == "difficulty")
    {
        sSettings.difficulty = std::max<uint32>(50, std::min<uint32>(uint32(number), 200));
        saved = std::to_string(sSettings.difficulty);
        result = "Dungeon creatures now have " + saved + "% health and damage.";
    }
    else
    {
        result = "Unknown setting. Settings: xprate (0.5-10), cards (3-6), statevery (1-20), curse (0-100), friendly (0/1), "
                 "talents (0/1), revive (0/1), scaling (0/1), difficulty (50-200), team (0/1), partyxp (0-100), affixes (0-1000), "
                 "guardians (0-10000), champions (0-1440), hero (0/1).";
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
    Send(player, std::string("WC~setting~talents~") + (sSettings.talentCards ? "1" : "0"));
    Send(player, std::string("WC~setting~hero~") + (sSettings.heroMode ? "1" : "0"));
    Send(player, "WC~setting~guardians~" + std::to_string(sSettings.guardianChance));
    Send(player, "WC~setting~champions~" + std::to_string(sSettings.championMinutes));
    Send(player, std::string("WC~setting~revive~") + (sSettings.friendRevive ? "1" : "0"));
    Send(player, std::string("WC~setting~scaling~") + (sSettings.instanceScaling ? "1" : "0"));
    Send(player, "WC~setting~difficulty~" + std::to_string(sSettings.difficulty));
    Send(player, std::string("WC~setting~team~") + (sSettings.teamCards ? "1" : "0"));
    Send(player, "WC~setting~partyxp~" + std::to_string(sSettings.partyXpBonus));
    Send(player, "WC~setting~affixes~" + std::to_string(sSettings.affixChance));
    Send(player, "WC~settings~end");
}

} // namespace WildCards
