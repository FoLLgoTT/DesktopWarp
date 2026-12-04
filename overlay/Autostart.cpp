#include "Autostart.h"

#include "Log.h"

#include <Windows.h>

#include <vector>

namespace
{
    const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    // Task Manager stores "disabled" here; first byte odd = disabled.
    const wchar_t kApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
    const wchar_t kValueName[] = L"DesktopWarp";

    std::wstring ExePath()
    {
        std::vector<wchar_t> buffer(32768);
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        return std::wstring(buffer.data(), length);
    }

    std::wstring ReadRunEntry()
    {
        DWORD size = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0)
            return {};
        std::wstring value(size / sizeof(wchar_t), L'\0');
        if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS)
            return {};
        value.resize(wcsnlen(value.c_str(), value.size()));
        return value;
    }

    std::wstring ExeOfCommandLine(const std::wstring& commandLine)
    {
        if (!commandLine.empty() && commandLine.front() == L'"')
        {
            const auto end = commandLine.find(L'"', 1);
            return commandLine.substr(1, end == std::wstring::npos ? std::wstring::npos : end - 1);
        }
        return commandLine.substr(0, commandLine.find(L' '));
    }

    bool DisabledInTaskManager()
    {
        BYTE data[12] = {};
        DWORD size = sizeof(data);
        return RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, kValueName, RRF_RT_REG_BINARY, nullptr, data, &size) == ERROR_SUCCESS &&
               size >= 1 && (data[0] & 1) != 0;
    }

    std::wstring RegError(LSTATUS status)
    {
        return HrText(HRESULT_FROM_WIN32(static_cast<unsigned long>(status)));
    }
}

bool IsAutostartEnabled()
{
    const std::wstring entry = ReadRunEntry();
    return !entry.empty() && _wcsicmp(ExeOfCommandLine(entry).c_str(), ExePath().c_str()) == 0 && !DisabledInTaskManager();
}

bool SetAutostart(bool enable, const std::wstring& configPath, std::wstring& error)
{
    // Also clear a "disabled" flag from Task Manager, otherwise enabling would have no effect.
    const LSTATUS approved = RegDeleteKeyValueW(HKEY_CURRENT_USER, kApprovedKey, kValueName);
    if (approved != ERROR_SUCCESS && approved != ERROR_FILE_NOT_FOUND)
    {
        error = L"Could not reset the startup state: " + RegError(approved);
        return false;
    }

    if (!enable)
    {
        const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kValueName);
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND)
        {
            error = L"Could not remove the autostart entry: " + RegError(status);
            return false;
        }
        return true;
    }

    std::wstring commandLine = L"\"" + ExePath() + L"\"";
    if (!configPath.empty())
        commandLine += L" --config \"" + configPath + L"\"";
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kValueName, REG_SZ, commandLine.c_str(),
                                           static_cast<DWORD>((commandLine.size() + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS)
    {
        error = L"Could not write the autostart entry: " + RegError(status);
        return false;
    }
    return true;
}
