/*
 * Wild Cards of Azeroth: the `.wc` chat commands. See WildCards.h.
 *
 * Every player can use the commands the addon sends (sync, open, pick,
 * reroll, banish, skip). The rest change other players' cards and need GM
 * rights: the host of a lobby has them on their own world.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 */

#include "Chat.h"
#include "Player.h"
#include "WorldSession.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "WildCards.h"

#include <cstring>
#include <functional>
#include <string>
#include <vector>

static char const* const WildCardsHelp =
    "Wild Cards: .wc open | pick <n> | reroll | banish <n> | skip | sync | book | reader | unlearn <card> | revive <name>. "
    "Host: .wc [@Name] info | give <card or spell id> | take <card or spell id> | deal ability|talent|ultimate|team|pack|rarepack|epicpack|stat [n] | stat <id> <percent> | stats | reset "
    "| heal | speed <0.5-5> | fly on|off | gold <n> | item <id> [count] | gear <2-4> | mount 40|60 "
    "| champion | affix [molten|vampiric|swift|shielded|frenzied|armored] (on your target) "
    "(acts on @Name, your target, or yourself); .wc gm list|players|log|items|npcs; .wc settings; .wc set <setting> <value> (host only).";

bool ChatHandler::HandleWildCardsCommand(char* args)
{
    Player* player = m_session ? m_session->GetPlayer() : nullptr;
    if (!player)
        return false;

    char* word = ExtractLiteralArg(&args);
    std::string sub = word ? word : "";
    std::string error;

    auto report = [&](bool ok) -> bool
    {
        if (!ok)
        {
            std::string line = "WC~err~" + error;
            SendSysMessage(line.c_str());
        }
        return true;    // errors go to the addon, not the generic "wrong syntax" text
    };

    // ---- What the addon sends ----------------------------------------------
    if (sub.empty() || sub == "help")
    {
        SendSysMessage(WildCardsHelp);
        return true;
    }
    if (sub == "sync")
    {
        WildCards::Sync(player);
        return true;
    }
    if (sub == "open")
    {
        WildCards::Open(player);
        return true;
    }
    if (sub == "pick")
    {
        uint32 index = 0;
        if (!ExtractUInt32(&args, index))
        {
            error = "Pick which card? .wc pick <number>";
            return report(false);
        }
        return report(WildCards::Pick(player, index, error));
    }
    if (sub == "reroll")
        return report(WildCards::Reroll(player, error));
    if (sub == "banish")
    {
        uint32 index = 0;
        if (!ExtractUInt32(&args, index))
        {
            error = "Banish which card? .wc banish <number>";
            return report(false);
        }
        return report(WildCards::Banish(player, index, error));
    }
    if (sub == "skip")
        return report(WildCards::Skip(player, error));
    if (sub == "book")
    {
        WildCards::SendBook(player);
        return true;
    }
    if (sub == "reader")
        return report(WildCards::ShowReader(player, error));
    if (sub == "vendor")
        return report(WildCards::ShowVendor(player, error));
    if (sub == "buy")
    {
        uint32 tier = 0;
        if (!ExtractUInt32(&args, tier) || tier < 1 || tier > 3)
        {
            error = "Buy which pack? .wc buy 1 (Common), 2 (Rare) or 3 (Epic)";
            return report(false);
        }
        return report(WildCards::BuyPack(player, tier - 1, error));
    }
    if (sub == "unlearn")
    {
        uint32 cardId = 0;
        if (!ExtractUInt32(&args, cardId))
        {
            error = "Unlearn which card? .wc unlearn <card id>";
            return report(false);
        }
        return report(WildCards::Unlearn(player, cardId, error));
    }
    if (sub == "revive")
    {
        char* name = ExtractLiteralArg(&args);
        if (!name)
        {
            error = "Revive whom? .wc revive <name>";
            return report(false);
        }
        return report(WildCards::Revive(player, name, error));
    }

    // ---- Host / GM tools ---------------------------------------------------
    if (m_session->GetSecurity() < SEC_GAMEMASTER)
    {
        SendSysMessage("Only the host (or a co-host) can use that Wild Cards command.");
        return true;
    }

    // `.wc @Name <command> ...` acts on that player; otherwise on your target, or yourself.
    Player* target = nullptr;
    if (!sub.empty() && sub[0] == '@')
    {
        std::string name = sub.substr(1);
        if (!normalizePlayerName(name) || !(target = ObjectAccessor::FindPlayerByName(name.c_str())))
        {
            SendSysMessage("WC~err~That player isn't online.");
            return true;
        }
        char* next = ExtractLiteralArg(&args);
        sub = next ? next : "";
    }
    if (!target)
        target = GetSelectedPlayer();
    if (!target)
        target = player;
    std::string const argsText = args ? args : "";

    if (sub == "gm")
    {
        char* what = ExtractLiteralArg(&args);
        std::string list = what ? what : "";
        if (list == "list")
            SendWildCardsCommandList();
        else if (list == "players")
            WildCards::SendPlayers(player);
        else if (list == "log")
            WildCards::SendGmLog(player);
        else if (list == "items")
        {
            // .wc gm items <slot> <min level> <max level> <quality 2-4>
            char* slot = ExtractLiteralArg(&args);
            uint32 low = 1, high = 60, quality = 2;
            ExtractOptUInt32(&args, low, 1);
            ExtractOptUInt32(&args, high, 60);
            ExtractOptUInt32(&args, quality, 2);
            WildCards::SendItemSearch(player, slot ? slot : "", low, high, quality);
        }
        else if (list == "npcs")
        {
            // .wc gm npcs <min level> <max level> <rank 0-4>
            uint32 low = 1, high = 60, rank = 0;
            ExtractOptUInt32(&args, low, 1);
            ExtractOptUInt32(&args, high, 60);
            ExtractOptUInt32(&args, rank, 0);
            WildCards::SendNpcSearch(player, low, high, rank);
        }
        else
            SendSysMessage("Usage: .wc gm list|players|log|items|npcs");
        return true;
    }
    if (sub == "settings")
    {
        WildCards::SendSettings(player);
        return true;
    }
    if (sub == "set")
    {
        if (m_session->GetSecurity() < SEC_ADMINISTRATOR)
        {
            SendSysMessage("WC~err~Only the host can change this world's settings.");
            return true;
        }
        char* key = ExtractLiteralArg(&args);
        char* value = ExtractLiteralArg(&args);
        std::string result;
        if (!key || !value)
            result = "Usage: .wc set <xprate|cards|statevery|curse|friendly|talents|revive|scaling|difficulty> <value>";
        else if (WildCards::SetSetting(key, value, result))
            WildCards::SendSettings(player);
        SendSysMessage(result.c_str());
        return true;
    }

    std::string result;
    bool ok = false;
    if (sub == "info")
    {
        result = WildCards::Describe(target);
        ok = true;
    }
    else if (sub == "stats")
    {
        result = WildCards::ListStats();
        ok = true;
    }
    else if (sub == "give" || sub == "take")
    {
        uint32 id = ExtractSpellIdFromLink(&args);
        if (!id && !argsText.empty())
            id = WildCards::SpellForCardName(argsText);   // "Fireball"
        if (!id)
            result = "Usage: .wc " + sub + " <ability name, spell id, card id or spell link>";
        else if (sub == "give")
            ok = WildCards::GiveAbility(target, id, result);
        else
            ok = WildCards::TakeAbility(target, id, result);
    }
    else if (sub == "deal")
    {
        char* kind = ExtractLiteralArg(&args);
        uint32 count = 1;
        ExtractOptUInt32(&args, count, 1);
        std::string what = kind ? kind : "";
        if (what != "ability" && what != "stat" && what != "talent" && what != "ultimate")
            result = "Usage: .wc deal ability|talent|ultimate|stat [count]";
        else
            ok = WildCards::AddKindPick(target, what, count, result);
    }
    else if (sub == "stat")
    {
        uint32 statId = 0;
        float value = 0.0f;
        if (!ExtractUInt32(&args, statId) || !ExtractFloat(&args, value))
            result = "Usage: .wc stat <stat id> <percent>. " + WildCards::ListStats();
        else
            ok = WildCards::AddStat(target, statId, value, result);
    }
    else if (sub == "reset")
        ok = WildCards::ResetCards(target, result);
    else if (sub == "heal")
        ok = WildCards::GmHeal(target, result);
    else if (sub == "speed")
    {
        float rate = 1.0f;
        if (!ExtractFloat(&args, rate))
            result = "Usage: .wc [@Name] speed <0.5-5>";
        else
            ok = WildCards::GmSpeed(target, rate, result);
    }
    else if (sub == "fly")
    {
        bool on = true;
        if (!ExtractOnOff(&args, on))
            result = "Usage: .wc [@Name] fly on|off";
        else
            ok = WildCards::GmFly(target, on, result);
    }
    else if (sub == "gold")
    {
        uint32 gold = 0;
        if (!ExtractUInt32(&args, gold))
            result = "Usage: .wc [@Name] gold <amount>";
        else
            ok = WildCards::GmGold(target, gold, result);
    }
    else if (sub == "item")
    {
        uint32 entry = 0, count = 1;
        if (!ExtractUint32KeyFromLink(&args, "Hitem", entry))
            result = "Usage: .wc [@Name] item <item id or link> [count]";
        else
        {
            ExtractOptUInt32(&args, count, 1);
            ok = WildCards::GmItem(target, entry, count, result);
        }
    }
    else if (sub == "mount")
    {
        uint32 level = 40;
        ExtractOptUInt32(&args, level, 40);
        ok = WildCards::GmMount(target, level >= 60, result);
    }
    else if (sub == "gear")
    {
        uint32 quality = 2;
        ExtractOptUInt32(&args, quality, 2);
        ok = WildCards::GmGear(target, quality, result);
    }
    else if (sub == "champion")
        ok = WildCards::SummonChampion(player, result);
    else if (sub == "affix")
        ok = WildCards::ForceAffix(GetSelectedCreature(), argsText, result);
    else
        result = WildCardsHelp;

    // Card changes on someone else go in the lobby's GM log.
    if (ok && target != player && sub != "info" && sub != "stats")
        WildCards::OnGmCommand(player, "wc " + sub + (argsText.empty() ? "" : " " + argsText), target);

    SendSysMessage(result.c_str());
    return true;
}

// `.wc gm list`: every command this account may use, with its help, for the
// addon's GM menu (WC~cmd~<full name>~<security>~<help>).
void ChatHandler::SendWildCardsCommandList()
{
    std::vector<std::string> lines;
    std::function<void(ChatCommand*, std::string const&)> walk = [&](ChatCommand* table, std::string const& prefix)
    {
        for (ChatCommand* command = table; command && command->Name; ++command)
        {
            if (!isAvailable(*command))
                continue;
            std::string name = command->Name;
            std::string full = prefix.empty() ? name : (name.empty() ? prefix : prefix + " " + name);
            if (command->Handler && !full.empty())
            {
                std::string help = command->Help.substr(0, 170);
                for (char& c : help)
                    if (c == '~' || c == '|' || c == '\n' || c == '\r')
                        c = ' ';
                lines.push_back("WC~cmd~" + full + "~" + std::to_string(uint32(command->SecurityLevel)) + "~" + help);
            }
            if (command->ChildCommands && !name.empty())
                walk(command->ChildCommands, full);
        }
    };
    walk(getCommandTable(), "");

    SendSysMessage("WC~cmds~begin");
    for (std::string const& line : lines)
        SendSysMessage(line.c_str());
    SendSysMessage("WC~cmds~end");
}
