#pragma once

#include <d2d1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <string>
#include <vector>

// One row of the on-screen display.
struct OsdLine
{
    enum class Kind
    {
        Title,
        Text,
        Hint,   // smaller and dimmed
        Param,  // label, then a bar with the value embedded
        Gap,    // small vertical space
    };

    Kind kind = Kind::Text;
    std::wstring text;    // Param: the label
    std::wstring value;   // Param: shown centered in the bar
    float bar = 0.0f;     // Param: value position in the bar, 0..1
    float origin = 0.0f;  // Param: the fill runs from here (position of the default value) to bar
    bool selected = false;

    bool operator==(const OsdLine&) const = default;
};

// On-screen display: renders rows of text and parameter bars on a semi-transparent panel into a texture (BGRA,
// premultiplied alpha) with Direct2D/DirectWrite. The warp shader composites it into the desktop image before warping,
// so it appears undistorted on the curved screen like everything else.
class OsdText
{
public:
    bool Init(ID3D11Device* device, std::wstring& error);

    // Renders the rows with the given font height in pixels. xScale scales the panel horizontally (1 / factor of an
    // anamorphic lens that stretches it back). Returns false on error; the texture is then invalid.
    bool Render(const std::vector<OsdLine>& lines, float fontSize, float xScale, std::wstring& error);

    ID3D11ShaderResourceView* View() const { return m_view.Get(); }
    unsigned Width() const { return m_width; }
    unsigned Height() const { return m_height; }

private:
    bool CreateTarget(unsigned width, unsigned height, std::wstring& error);

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID2D1Factory> m_d2d;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwrite;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_view;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> m_target;
    unsigned m_width = 0;
    unsigned m_height = 0;
};
