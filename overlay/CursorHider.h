#pragma once

// Hides the system mouse cursor globally via the Magnification API (the cursor is drawn warped by the
// overlay instead). The cursor is shown again on Show(), on destruction and when the process exits.
class CursorHider
{
public:
    CursorHider() = default;
    ~CursorHider();
    CursorHider(const CursorHider&) = delete;
    CursorHider& operator=(const CursorHider&) = delete;

    bool Init();
    void SetHidden(bool hidden);
    bool Hidden() const { return m_hidden; }

    // For console/shutdown handlers: restore without locking.
    static void EmergencyShow();

private:
    bool m_initialized = false;
    bool m_hidden = false;
};
