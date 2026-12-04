#include "Log.h"

#include <Windows.h>

#include <mutex>

namespace
{
	std::mutex g_mutex;
	HANDLE g_out = nullptr;
	bool g_outIsConsole = false;
	HANDLE g_file = INVALID_HANDLE_VALUE;

	bool Valid(HANDLE h)
	{
		return h != nullptr && h != INVALID_HANDLE_VALUE;
	}

	void WriteUtf8(HANDLE handle, const std::wstring& text)
	{
		if (!Valid(handle))
			return;
		const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
		std::string utf8(size, '\0');
		WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), size, nullptr, nullptr);
		DWORD written = 0;
		WriteFile(handle, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
	}

	void WriteOut(const std::wstring& text)
	{
		if (!Valid(g_out))
			return;
		if (g_outIsConsole)
		{
			DWORD written = 0;
			WriteConsoleW(g_out, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
		}
		else
		{
			WriteUtf8(g_out, text);
		}
	}
}

void LogInit(const std::wstring& logFile, bool attachConsole)
{
	g_out = GetStdHandle(STD_OUTPUT_HANDLE);
	if (!Valid(g_out) && attachConsole && AttachConsole(ATTACH_PARENT_PROCESS))
		g_out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	DWORD mode = 0;
	g_outIsConsole = Valid(g_out) && GetConsoleMode(g_out, &mode);
	if (g_outIsConsole && !attachConsole)
		g_out = nullptr;  // never write into a console we did not ask for (e.g. the calibration console)

	if (!logFile.empty())
		g_file = CreateFileW(logFile.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void Print(const std::wstring& text)
{
	std::lock_guard lock(g_mutex);
	WriteOut(text);
}

void Log(const std::wstring& text)
{
	std::lock_guard lock(g_mutex);

	SYSTEMTIME t;
	GetLocalTime(&t);
	wchar_t stamp[32];
	swprintf_s(stamp, L"%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
	const std::wstring line = stamp + text + L"\r\n";

	WriteOut(line);
	WriteUtf8(g_file, line);
	OutputDebugStringW(line.c_str());
}

std::wstring HrText(long hr)
{
	wchar_t code[16];
	swprintf_s(code, L"0x%08X", static_cast<unsigned>(hr));
	std::wstring text = code;
	wchar_t* message = nullptr;
	if (FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
					   static_cast<DWORD>(hr), 0, reinterpret_cast<wchar_t*>(&message), 0, nullptr) && message)
	{
		std::wstring m = message;
		LocalFree(message);
		while (!m.empty() && (m.back() == L'\n' || m.back() == L'\r' || m.back() == L' '))
			m.pop_back();
		text += L" (" + m + L")";
	}
	return text;
}
