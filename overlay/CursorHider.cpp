#include "CursorHider.h"

#include <Windows.h>
#include <magnification.h>

CursorHider::~CursorHider()
{
    SetHidden(false);
    if (m_initialized)
        MagUninitialize();
}

bool CursorHider::Init()
{
    if (!m_initialized)
        m_initialized = MagInitialize() != FALSE;
    return m_initialized;
}

void CursorHider::SetHidden(bool hidden)
{
    if (!m_initialized || hidden == m_hidden)
        return;
    if (MagShowSystemCursor(hidden ? FALSE : TRUE))
        m_hidden = hidden;
}

void CursorHider::EmergencyShow()
{
    MagShowSystemCursor(TRUE);
}
