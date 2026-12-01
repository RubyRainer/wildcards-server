/*
 * Wild Cards of Azeroth: what the GM Menu's buttons need from the server.
 *
 *   - actions on a player (`.wc @Name heal|speed|fly|gold|item|gear`) for the
 *     Players and Items tabs, which no stock command does by name;
 *   - lists for the menu's pickers (`.wc gm items ...`, `.wc gm npcs ...`);
 *   - which GM Menu tabs a co-host may use (the host ticks them in the lobby
 *     or on the server's admin page; the lobby agent keeps them in
 *     realmd.wildcards_cohost), checked for every command a co-host runs.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 */

#include "WildCards.h"
#include "Player.h"
#include "Chat.h"
#include "Database/DatabaseEnv.h"
#include "ObjectMgr.h"
#include "SQLStorages.h"
#include "Item.h"
#include "Mail.h"
#include "WorldSession.h"
#include "Utilities/Random.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace WildCards
{
    static void Line(Player* player, std::string const& text)
    {
        if (player && player->GetSession())
            ChatHandler(player->GetSession()).SendSysMessage(text.c_str());
    }

    static std::string Clean(char const* text)
    {
        std::string clean = text ? text : "";
        for (char& c : clean)
            if (c == '~' || c == '|' || c == '\n' || c == '\r')
                c = ' ';
        return clean;
    }

    // ---- Actions on a player ------------------------------------------------

    bool GmHeal(Player* target, std::string& result)
    {
        if (!target->IsAlive())
        {
            result = std::string(target->GetName()) + " is dead: revive them first.";
            return false;
        }
        target->SetHealth(target->GetMaxHealth());
        for (Powers power : { POWER_MANA, POWER_ENERGY })
            if (target->GetMaxPower(power))
                target->SetPower(power, target->GetMaxPower(power));
        result = std::string("Healed ") + target->GetName() + " fully.";
        return true;
    }

    bool GmSpeed(Player* target, float rate, std::string& result)
    {
        if (rate < 0.5f || rate > 5.0f)
        {
            result = "Speeds go from 0.5 to 5.";
            return false;
        }
        if (target->IsTaxiFlying())
        {
            result = std::string(target->GetName()) + " is on a flight path; try when they land.";
            return false;
        }
        for (UnitMoveType type : { MOVE_WALK, MOVE_RUN, MOVE_RUN_BACK, MOVE_SWIM, MOVE_SWIM_BACK })
            target->SetSpeedRate(type, rate);
        std::ostringstream text;
        text << target->GetName() << " now runs at " << rate << "x speed (until they log out).";
        result = text.str();
        return true;
    }

    bool GmFly(Player* target, bool on, std::string& result)
    {
        target->SetCheatFly(on, true);
        result = std::string(target->GetName()) + (on ? " can fly (jump to go up)." : " can't fly any more.");
        return true;
    }

    bool GmGold(Player* target, uint32 gold, std::string& result)
    {
        if (gold < 1 || gold > 10000)
        {
            result = "Give 1 to 10000 gold.";
            return false;
        }
        uint32 copper = gold * 10000;
        if (target->GetMoney() + copper > MAX_MONEY_AMOUNT)
            copper = MAX_MONEY_AMOUNT - target->GetMoney();
        target->ModifyMoney(int32(copper));
        result = "Gave " + std::to_string(copper / 10000) + " gold to " + target->GetName() + ".";
        return true;
    }

    // Riding skills a mount needs (vanilla mounts ask for one of these).
    static bool IsRidingSkill(uint32 skill)
    {
        switch (skill)
        {
            case 148: case 149: case 150: case 152: case 533: case 553: case 554: case 713:
                return true;
            default:
                return false;
        }
    }

    // Into their bags, or by mail when they're full. Returns false only if the
    // item doesn't exist.
    static bool GiveOrMail(Player* target, uint32 entry, uint32 count, bool& mailed)
    {
        ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
        if (!proto)
            return false;
        // A mount: teach its riding skill too.
        if (proto->RequiredSkill && IsRidingSkill(proto->RequiredSkill) && target->GetSkillValue(proto->RequiredSkill) < proto->RequiredSkillRank)
            target->SetSkill(proto->RequiredSkill, 150, 150);
        uint32 left = count;
        while (left > 0)
        {
            uint32 stack = std::min<uint32>(left, std::max<uint32>(1, proto->GetMaxStackSize()));
            if (!target->StoreNewItemInBestSlots(entry, stack))
                break;
            left -= stack;
        }
        if (left == 0)
            return true;
        mailed = true;
        MailDraft draft;
        draft.SetSubjectAndBody("From the host", "Your bags were full, so this came by mail.");
        while (left > 0)
        {
            uint32 stack = std::min<uint32>(left, std::max<uint32>(1, proto->GetMaxStackSize()));
            if (Item* item = Item::CreateItem(entry, stack, ObjectGuid()))
            {
                item->SaveToDB();
                draft.AddItem(item);
            }
            left -= stack;
        }
        draft.SendMailTo(MailReceiver(target), MailSender(MAIL_NORMAL, uint32(0), MAIL_STATIONERY_GM));
        return true;
    }

    bool GmItem(Player* target, uint32 entry, uint32 count, std::string& result)
    {
        ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
        if (!proto)
        {
            result = "There's no item " + std::to_string(entry) + ".";
            return false;
        }
        count = std::max<uint32>(1, std::min<uint32>(count, 200));
        bool mailed = false;
        GiveOrMail(target, entry, count, mailed);
        result = "Gave " + std::string(target->GetName()) + " " + (count > 1 ? std::to_string(count) + "x " : "") + Clean(proto->Name1)
            + (mailed ? " (bags full: sent by mail)." : ".");
        return true;
    }

    // A mount their race can ride (vanilla mounts are race-locked), with its
    // riding skill: a level 40 one, or (epic) a level 60 swift one.
    bool GmMount(Player* target, bool epic, std::string& result)
    {
        static uint32 const Normal[] = { 5656, 2414, 2411, 1132, 5665, 5864, 5873, 8631, 8632, 8563, 8595, 8588, 8592,
            13331, 13332, 15277, 15290 };
        static uint32 const Swift[] = { 18776, 18777, 18778, 18797, 18798, 18785, 18786, 18766, 18767, 18774, 18772,
            18790, 18788, 13334, 18791, 18793, 18794 };
        std::vector<uint32> fits;
        for (uint32 entry : epic ? std::vector<uint32>(std::begin(Swift), std::end(Swift)) : std::vector<uint32>(std::begin(Normal), std::end(Normal)))
            if (ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry))
                if (proto->AllowableRace == uint32(-1) || (proto->AllowableRace & target->GetRaceMask()))
                    fits.push_back(entry);
        if (fits.empty())
        {
            result = "No mount here fits " + std::string(target->GetName()) + "'s race.";
            return false;
        }
        uint32 entry = fits[urand(0, uint32(fits.size()) - 1)];
        bool mailed = false;
        GiveOrMail(target, entry, 1, mailed);
        ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
        result = "Gave " + std::string(target->GetName()) + " " + Clean(proto->Name1) + " and riding"
            + (target->GetLevel() < proto->RequiredLevel ? " (they can ride it from level " + std::to_string(proto->RequiredLevel) + ")" : "")
            + (mailed ? " (bags full: sent by mail)." : ".");
        return true;
    }

    // ---- Gear ------------------------------------------------------------------

    // The menu's slot names, as inventory types.
    static std::vector<uint32> SlotTypes(std::string const& slot)
    {
        if (slot == "head") return { INVTYPE_HEAD };
        if (slot == "neck") return { INVTYPE_NECK };
        if (slot == "shoulder") return { INVTYPE_SHOULDERS };
        if (slot == "back") return { INVTYPE_CLOAK };
        if (slot == "chest") return { INVTYPE_CHEST, INVTYPE_ROBE };
        if (slot == "wrist") return { INVTYPE_WRISTS };
        if (slot == "hands") return { INVTYPE_HANDS };
        if (slot == "waist") return { INVTYPE_WAIST };
        if (slot == "legs") return { INVTYPE_LEGS };
        if (slot == "feet") return { INVTYPE_FEET };
        if (slot == "finger") return { INVTYPE_FINGER };
        if (slot == "trinket") return { INVTYPE_TRINKET };
        if (slot == "onehand") return { INVTYPE_WEAPON, INVTYPE_WEAPONMAINHAND };
        if (slot == "offhand") return { INVTYPE_WEAPONOFFHAND, INVTYPE_HOLDABLE, INVTYPE_SHIELD };
        if (slot == "twohand") return { INVTYPE_2HWEAPON };
        if (slot == "ranged") return { INVTYPE_RANGED, INVTYPE_THROWN, INVTYPE_RANGEDRIGHT };
        return {};
    }

    // Gear in that slot, required level minLevel..maxLevel, of one quality
    // (2 green, 3 blue, 4 epic): WC~items~begin, WC~itm~<entry>~<quality>~<level>~<name>, WC~items~end.
    void SendItemSearch(Player* gm, std::string const& slot, uint32 minLevel, uint32 maxLevel, uint32 quality)
    {
        std::vector<uint32> types = SlotTypes(slot);
        struct Found { uint32 entry, level; std::string name; };
        std::vector<Found> found;
        if (!types.empty() && quality >= 2 && quality <= 4)
        {
            minLevel = std::max<uint32>(1, minLevel);
            maxLevel = std::min<uint32>(60, std::max(minLevel, maxLevel));
            for (uint32 level = minLevel; level <= maxLevel; ++level)
                for (uint32 entry : PackGear(level, quality - 2))
                    if (ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry))
                        if (std::find(types.begin(), types.end(), proto->InventoryType) != types.end())
                            found.push_back({ entry, proto->RequiredLevel, Clean(proto->Name1) });
        }
        std::sort(found.begin(), found.end(), [](Found const& a, Found const& b)
        {
            return a.level != b.level ? a.level > b.level : a.name < b.name;
        });
        if (found.size() > 80)
            found.resize(80);
        Line(gm, "WC~items~begin");
        for (Found const& item : found)
            Line(gm, "WC~itm~" + std::to_string(item.entry) + "~" + std::to_string(quality) + "~" + std::to_string(item.level) + "~" + item.name);
        Line(gm, "WC~items~end");
    }

    // A piece for each slot, for their level: quality 2 green, 3 blue, 4 epic
    // (a lower one where none is found).
    bool GmGear(Player* target, uint32 quality, std::string& result)
    {
        if (quality < 2 || quality > 4)
        {
            result = "Gear sets come in green (2), blue (3) or epic (4).";
            return false;
        }
        uint32 level = std::max<uint32>(1, std::min<uint32>(target->GetLevel(), 60));
        static char const* const Slots[] = { "head", "neck", "shoulder", "back", "chest", "wrist", "hands", "waist",
            "legs", "feet", "finger", "finger", "trinket", "twohand", "ranged" };
        uint32 given = 0;
        bool mailed = false;
        std::set<uint32> had;
        for (char const* slot : Slots)
        {
            std::vector<uint32> types = SlotTypes(slot);
            uint32 chosen = 0;
            for (int q = int(quality) - 2; q >= 0 && !chosen; --q)
                for (uint32 spread = 5; spread <= 20 && !chosen; spread += 5)
                {
                    std::vector<uint32> candidates;
                    uint32 low = level > spread ? level - spread : 1;
                    for (uint32 l = low; l <= level; ++l)
                        for (uint32 entry : PackGear(l, uint32(q)))
                        {
                            ItemPrototype const* proto = sObjectMgr.GetItemPrototype(entry);
                            if (!proto || had.count(entry) || std::find(types.begin(), types.end(), proto->InventoryType) == types.end())
                                continue;
                            if (proto->AllowableRace != uint32(-1) && !(proto->AllowableRace & target->GetRaceMask()))
                                continue;
                            candidates.push_back(entry);
                        }
                    if (!candidates.empty())
                        chosen = candidates[urand(0, uint32(candidates.size()) - 1)];
                }
            if (!chosen)
                continue;
            had.insert(chosen);
            GiveOrMail(target, chosen, 1, mailed);
            ++given;
        }
        static char const* const Names[] = { "green", "blue", "epic" };
        result = "Gave " + std::string(target->GetName()) + " a " + Names[quality - 2] + " gear set for level " + std::to_string(level)
            + " (" + std::to_string(given) + " pieces" + (mailed ? ", some by mail: their bags were full" : "") + ").";
        return given > 0;
    }

    // ---- Monsters for the World tab's spawner ----------------------------------

    // Creatures of level minLevel..maxLevel and a rank (0 normal, 1 elite,
    // 2 rare elite, 3 boss, 4 rare) that aren't townsfolk:
    // WC~npcs~begin, WC~npc~<entry>~<level>~<rank>~<name>, WC~npcs~end.
    void SendNpcSearch(Player* gm, uint32 minLevel, uint32 maxLevel, uint32 rank)
    {
        struct Found { uint32 entry, level; std::string name; };
        std::vector<Found> found;
        std::set<std::string> names;
        for (auto const& itr : sObjectMgr.GetCreatureInfoMap())
        {
            CreatureInfo const* info = itr.second.get();
            if (!info || info->rank != rank || info->npc_flags || info->name.empty())
                continue;
            if (info->level_max < minLevel || info->level_min > maxLevel)
                continue;
            if (info->type == CREATURE_TYPE_CRITTER || info->type == CREATURE_TYPE_NOT_SPECIFIED || info->type == CREATURE_TYPE_TOTEM)
                continue;
            std::string name = Clean(info->name.c_str());
            bool odd = false;
            for (char const* word : { "Trigger", "trigger", "DND", "[", "Test", "UNUSED", "Unused", "zz", "Dummy", "Invisible", "(", "Visual", "Bunny", "Spawn" })
                if (name.find(word) != std::string::npos)
                    odd = true;
            if (odd || names.count(name))
                continue;
            names.insert(name);
            found.push_back({ info->entry, info->level_max, name });
        }
        std::sort(found.begin(), found.end(), [](Found const& a, Found const& b)
        {
            return a.level != b.level ? a.level > b.level : a.name < b.name;
        });
        if (found.size() > 80)
            found.resize(80);
        Line(gm, "WC~npcs~begin");
        for (Found const& npc : found)
            Line(gm, "WC~npc~" + std::to_string(npc.entry) + "~" + std::to_string(npc.level) + "~" + std::to_string(rank) + "~" + npc.name);
        Line(gm, "WC~npcs~end");
    }

    // ---- Co-hosts' tabs ----------------------------------------------------------

    // "*" (every tab: the host, or a co-host the host didn't limit), or a comma list.
    std::string CoHostTabs(WorldSession const* session)
    {
        if (!session || session->GetSecurity() >= SEC_ADMINISTRATOR)
            return "*";
        std::unique_ptr<QueryResult> result = LoginDatabase.PQuery("SELECT `tabs` FROM `wildcards_cohost` WHERE `id` = %u", session->GetAccountId());
        if (!result)
            return "*";
        return result->Fetch()[0].GetCppString();
    }

    // The GM Menu tab(s) a command belongs to. Empty: always allowed (the card
    // commands every player uses, and the menu's own lists).
    static std::vector<std::string> TabsOf(std::string const& command)
    {
        std::istringstream words(command);
        std::string first, second;
        words >> first;
        std::transform(first.begin(), first.end(), first.begin(), ::tolower);
        if (first == "wc")
        {
            words >> second;
            if (!second.empty() && second[0] == '@')
                words >> second;
            std::transform(second.begin(), second.end(), second.begin(), ::tolower);
            for (char const* sub : { "give", "take", "deal", "stat", "stats", "reset", "info" })
                if (second == sub)
                    return { "cards" };
            for (char const* sub : { "item", "gold", "gear", "mount" })
                if (second == sub)
                    return { "items" };
            for (char const* sub : { "heal", "speed", "fly" })
                if (second == sub)
                    return { "players" };
            for (char const* sub : { "champion", "affix", "set" })
                if (second == sub)
                    return { "world" };
            return {};
        }
        for (char const* name : { "goname", "namego", "appear", "summon", "recall" })
            if (first == name)
                return { "players", "teleport" };
        for (char const* name : { "revive", "repairitems", "levelup", "mute", "unmute", "kick", "cheat", "modify", "maxskill" })
            if (first == name)
                return { "players" };
        if (first == "tele" || first == "go")
            return { "teleport" };
        for (char const* name : { "additem", "additemset", "send" })
            if (first == name)
                return { "items" };
        for (char const* name : { "announce", "notify", "wchange", "respawn", "npc" })
            if (first == name)
                return { "world" };
        return { "advanced" };
    }

    bool CoHostMayUse(WorldSession const* session, std::string const& command, std::string& refusal)
    {
        if (!session || session->GetSecurity() >= SEC_ADMINISTRATOR || session->GetSecurity() <= SEC_PLAYER)
            return true;
        std::vector<std::string> tabs = TabsOf(command);
        if (tabs.empty())
            return true;
        std::string allowed = CoHostTabs(session);
        if (allowed == "*")
            return true;
        std::string list = "," + allowed + ",";
        for (std::string const& tab : tabs)
            if (list.find("," + tab + ",") != std::string::npos)
                return true;
        refusal = "The host hasn't given you the " + tabs[0] + " part of the GM Menu.";
        return false;
    }
}
