#pragma once

#include <string>

// "Start with Windows" via HKCU\Software\Microsoft\Windows\CurrentVersion\Run (per user, no admin rights).
// Explorer starts these entries with ShellExecute, so this also works for the UIAccess build.

// True if the Run entry points to this exe and is not disabled in Task Manager > Startup apps.
bool IsAutostartEnabled();

// configPath: passed as --config if not empty.
bool SetAutostart(bool enable, const std::wstring& configPath, std::wstring& error);
