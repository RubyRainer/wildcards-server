/*
 * Wild Cards of Azeroth: card-based leveling.
 *
 * Every level up deals ability cards (any class's abilities, favouring your
 * own class); every few levels an extra offer deals stat cards. Picks are
 * permanent and saved with the character. The Wild Cards addon draws the
 * offers; the server and addon talk in `WC~...` system messages and `.wc ...`
 * chat commands.
 *
 * This header is the module's whole surface: the core calls these hooks and
 * nothing else, so upstream merges stay small.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 */

#ifndef MANGOS_WILDCARDS_H
#define MANGOS_WILDCARDS_H

#include "Common.h"
#include <string>
#include <vector>

class Player;
class WorldSession;
class Unit;
class Creature;
class GameObject;
class Group;
class Item;
struct Loot;

namespace WildCards
{
    struct PlayerCards;

    // ---- Startup ----------------------------------------------------------
    void LoadFromDB();                                  // card pool and settings; also `.wc reload`

    // ---- Player lifecycle (called by the core) ----------------------------
    void OnLogin(Player* player);                       // in the world, packets sent
    void OnLevelChanged(Player* player, uint32 oldLevel);
    void OnSave(Player* player);                        // inside Player::SaveToDB's transaction
    void OnUpdate(Player* player, uint32 diff);
    void OnDestroy(Player* player);                     // ~Player
    void DeleteCharacter(uint32 lowGuid);               // Player::DeleteFromDB
    void OnXpAtLevelCap(Player* player, uint32 xp);     // XP earned at the level cap

    // ---- Stat card effects the core asks about ----------------------------
    bool  HasAllPowers(Unit const* unit);               // gains rage, mana and energy whatever its class
    bool  FriendlyFactions();                           // both factions' cities, guards and flight masters serve everyone
    float GroupXpBonus(uint32 members);                 // party kill XP: more per extra member (host option)
    float XpMultiplier(Player const* player);           // Experience Gain cards
    float GoldMultiplier(Player const* player);         // Gold Find cards
    float LifestealFraction(Player const* player);      // Lifesteal cards (0..1)
    float CooldownReduction(Player const* player);      // Cooldown Reduction cards (0..0.5)
    bool  TalentPointsOff();                            // talents come from cards: no talent points
    bool  HeroMode();                                   // no classes: every character is a Hero
    uint8 CreationClass(uint8 requested);               // the class a new character really gets

    // ---- Wild Cards: Classes (the class realm, WildCards.ClassRealm = 1) -----
    bool  ClassRealm();                                 // classes as normal, with the class's own new spells
    char const* TrainerTable(bool templates);           // ObjectMgr::LoadTrainers: the class realm adds the class trainers back
    void  PrepareClassRealm();                          // World start, before the trainers load: put the classes back
    bool  DummyEffect(Unit* caster, Unit* target, uint32 spellId);      // true: a class spell's dummy effect, handled
    uint32 CastSwap(Player* caster, uint32 spellId, Unit* target);      // the spell to cast instead (0: as asked)
    void  OnSummoned(Unit* caster, Creature* summon, uint32 spellId);   // a guardian a spell summoned, before it appears
    bool  HasOwnLook(uint32 spellId);                    // a class spell: the client draws its effects (cast packets always sent)

    // ---- Dungeon scaling (host option) --------------------------------------
    void OnCreatureCreated(Creature* creature);         // end of Creature::SelectLevel
    void OnCreatureCombat(Creature* creature);          // a creature starts a fight

    // ---- Monster affixes --------------------------------------------------------
    void OnCreatureHit(Creature* attacker, uint32 damage);  // a creature's melee hit landed (Vampiric)
    void OnCreatureDamaged(Creature* victim);               // a creature took damage and lives (Frenzied, Shielded)
    bool ForceAffix(Creature* creature, std::string const& name, std::string& result);  // .wc affix: the host gives a monster an affix

    // ---- Wild Card abilities ---------------------------------------------------------
    float  ComboMultiplier(Unit const* target, uint32 spellId);   // 0, or the damage factor of an elemental combo card
    uint32 SummonLevel(Unit const* caster, uint32 spellId);       // 0, or the level a Wild Card summon fights at

    // ---- World: Card Guardians, Card Shrines, Wild Card Champions -------------
    void OnCreatureKilled(Creature* creature, Player* tap, Group* group);   // Unit::Kill
    bool OnGameObjectUse(Player* player, GameObject* object);               // true: handled (a Card Shrine)
    bool SummonChampion(Player* player, std::string& result);               // .wc champion: a world boss now
    bool FillPackLoot(uint32 itemEntry, Loot& loot, Player* player);        // a Wild Card Pack opened: gear for the opener's level
    void OnQuestRewarded(Player* player, uint32 questId);                   // card quests, zone finales, bounties: card picks

    // ---- Player actions (`.wc` commands) ------------------------------------
    void Sync(Player* player);                          // resend everything to the addon
    void Open(Player* player);                          // show the waiting offer, dealing one if needed
    bool Pick(Player* player, uint32 index, std::string& error);
    bool Reroll(Player* player, std::string& error);
    bool Banish(Player* player, uint32 index, std::string& error);
    bool Skip(Player* player, std::string& error);
    void SendBook(Player* player);                      // every card, for the card book
    bool ShowReader(Player* player, std::string& error);                // at a Card Reader: the price to unlearn
    bool Unlearn(Player* player, uint32 cardId, std::string& error);    // at a Card Reader: unlearn a card for gold
    bool Revive(Player* player, std::string const& name, std::string& error);  // friend revive
    bool ShowVendor(Player* player, std::string& error);                // at a Card Vendor: the pack prices
    bool BuyPack(Player* player, uint32 tier, std::string& error);      // at a Card Vendor: buy a Sealed Card Pack
    bool OpenCardPack(Player* player, Item* item);                      // true: a Sealed Card Pack, opened (HandleOpenItemOpcode)

    // ---- Host / GM tools -------------------------------------------------
    uint32 SpellForCardName(std::string const& name);   // first rank of the card with that name (0: none)
    bool GiveAbility(Player* target, uint32 cardOrSpellId, std::string& result);
    bool TakeAbility(Player* target, uint32 cardOrSpellId, std::string& result);
    bool AddPick(Player* target, bool stat, uint32 count, std::string& result);
    bool AddKindPick(Player* target, std::string const& kind, uint32 count, std::string& result);  // ability|stat|talent|ultimate
    bool AddStat(Player* target, uint32 statId, float value, std::string& result);
    bool ResetCards(Player* target, std::string& result);
    std::string Describe(Player* target);               // one-line summary for `.wc info`
    std::string ListStats();                            // stat ids and names for `.wc stat`

    // ---- The host's GM tools -----------------------------------------------
    // The host's account has GM level 6, co-hosts 3-5 (the lobby agent sets 4).
    char const* RoleOf(Player const* player);           // "Host", "Co-host" or nullptr
    void OnGmCommand(Player* actor, std::string const& command, Player* selected);  // log what touches other players
    void SendGmLog(Player* player);
    void SendStaff(Player* only);                       // [Host]/[Co-host] tags; nullptr: to everyone online
    void SendPlayers(Player* player);                   // online players, for the GM menu's pickers
    bool SetSetting(std::string const& key, std::string const& value, std::string& result);  // host's world settings
    void SendSettings(Player* player);

    // ---- The GM Menu's buttons (WildCardsGm.cpp) ----------------------------
    std::vector<uint32> const& PackGear(uint32 level, uint32 quality);   // gear by required level, quality 0 green..2 epic
    bool GmHeal(Player* target, std::string& result);
    bool GmSpeed(Player* target, float rate, std::string& result);
    bool GmFly(Player* target, bool on, std::string& result);
    bool GmGold(Player* target, uint32 gold, std::string& result);
    bool GmItem(Player* target, uint32 entry, uint32 count, std::string& result);
    bool GmGear(Player* target, uint32 quality, std::string& result);
    bool GmMount(Player* target, bool epic, std::string& result);
    void SendItemSearch(Player* gm, std::string const& slot, uint32 minLevel, uint32 maxLevel, uint32 quality);
    void SendNpcSearch(Player* gm, uint32 minLevel, uint32 maxLevel, uint32 rank);
    std::string CoHostTabs(WorldSession const* session);                 // "*" or a comma list of GM Menu tabs
    bool CoHostMayUse(WorldSession const* session, std::string const& command, std::string& refusal);
}

#endif
