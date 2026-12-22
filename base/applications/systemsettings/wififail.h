/*
 * PROJECT:     LiberNT Settings
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     One visible Wi-Fi connection failure per network, however often it is reported
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#pragma once

#include <string>
#include <vector>

class WifiFailureTracker
{
public:
    struct Entry
    {
        std::wstring Ssid;
        unsigned long Reason;
    };

    bool Record(const std::wstring &ssid, unsigned long reason)
    {
        for (size_t i = 0; i < m_Entries.size(); i++)
        {
            if (m_Entries[i].Ssid != ssid)
                continue;
            if (m_Entries[i].Reason == reason)
                return false;
            m_Entries[i].Reason = reason;
            return true;
        }
        Entry entry = { ssid, reason };
        m_Entries.push_back(entry);
        return true;
    }

    bool Find(const std::wstring &ssid, unsigned long *reason) const
    {
        for (size_t i = 0; i < m_Entries.size(); i++)
        {
            if (m_Entries[i].Ssid == ssid)
            {
                if (reason)
                    *reason = m_Entries[i].Reason;
                return true;
            }
        }
        return false;
    }

    bool Clear(const std::wstring &ssid)
    {
        for (size_t i = 0; i < m_Entries.size(); i++)
        {
            if (m_Entries[i].Ssid == ssid)
            {
                m_Entries.erase(m_Entries.begin() + i);
                return true;
            }
        }
        return false;
    }

    bool ClearAll()
    {
        bool had = !m_Entries.empty();
        m_Entries.clear();
        return had;
    }

private:
    std::vector<Entry> m_Entries;
};
