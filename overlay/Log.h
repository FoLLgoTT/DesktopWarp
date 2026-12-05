#pragma once

#include <string>

// Output goes to the redirected stdout or the parent console (if attachConsole and one exists),
// an optional log file and the debugger.
void LogInit(const std::wstring& logFile, bool attachConsole);
void Print(const std::wstring& text);  // plain text, no timestamp, not written to the log file
void Log(const std::wstring& text);
std::wstring HrText(long hr);

// The calibration replaces the parent console with its own: console output is buffered in between and written to
// the parent console again afterwards (log file and debugger output continue unchanged).
void LogSuspendConsole();
void LogResumeConsole();
