#include "Osd.h"

#include "Log.h"

#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;

bool OsdText::Init(ID3D11Device* device, std::wstring& error)
{
    m_device = device;
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2d.GetAddressOf());
    if (SUCCEEDED(hr))
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(m_dwrite.GetAddressOf()));
    if (FAILED(hr))
    {
        error = L"Direct2D/DirectWrite not available: " + HrText(hr);
        return false;
    }
    return true;
}

bool OsdText::CreateTarget(unsigned width, unsigned height, std::wstring& error)
{
    m_target.Reset();
    m_view.Reset();
    m_texture.Reset();
    m_width = m_height = 0;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &m_texture);
    if (SUCCEEDED(hr))
        hr = m_device->CreateShaderResourceView(m_texture.Get(), nullptr, &m_view);
    ComPtr<IDXGISurface> surface;
    if (SUCCEEDED(hr))
        hr = m_texture.As(&surface);
    if (SUCCEEDED(hr))
    {
        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        hr = m_d2d->CreateDxgiSurfaceRenderTarget(surface.Get(), &props, &m_target);
    }
    if (FAILED(hr))
    {
        error = L"Could not create the OSD texture: " + HrText(hr);
        m_target.Reset();
        m_view.Reset();
        m_texture.Reset();
        return false;
    }
    m_width = width;
    m_height = height;
    return true;
}

bool OsdText::Render(const std::vector<OsdLine>& lines, float fontSize, float xScale, std::wstring& error)
{
    if (!m_d2d)
    {
        error = L"OSD not initialized.";
        return false;
    }
    using Kind = OsdLine::Kind;

    // fonts: title, normal text (also parameter labels), hints, values in the bars
    ComPtr<IDWriteTextFormat> titleFormat, textFormat, hintFormat, valueFormat;
    auto createFormat = [&](DWRITE_FONT_WEIGHT weight, float size, ComPtr<IDWriteTextFormat>& format) {
        HRESULT hr = m_dwrite->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                size, L"en-us", &format);
        if (SUCCEEDED(hr))
        {
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        return hr;
    };
    HRESULT hr = createFormat(DWRITE_FONT_WEIGHT_SEMI_BOLD, std::round(fontSize * 1.1f), titleFormat);
    if (SUCCEEDED(hr))
        hr = createFormat(DWRITE_FONT_WEIGHT_NORMAL, fontSize, textFormat);
    if (SUCCEEDED(hr))
        hr = createFormat(DWRITE_FONT_WEIGHT_NORMAL, std::round(fontSize * 0.85f), hintFormat);
    if (SUCCEEDED(hr))
        hr = createFormat(DWRITE_FONT_WEIGHT_SEMI_BOLD, std::round(fontSize * 0.9f), valueFormat);
    if (SUCCEEDED(hr))
        hr = valueFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    if (FAILED(hr))
    {
        error = L"OSD font: " + HrText(hr);
        return false;
    }

    // row heights and widths
    const float lineHeight = std::ceil(fontSize * 1.45f);
    const float padding = std::ceil(fontSize * 0.9f);
    const float minBarWidth = std::ceil(fontSize * 11.0f);
    const float barGap = std::ceil(fontSize * 1.2f);
    auto rowHeight = [&](Kind kind) {
        switch (kind)
        {
        case Kind::Title: return std::ceil(lineHeight * 1.2f);
        case Kind::Hint: return std::ceil(lineHeight * 0.85f);
        case Kind::Param: return std::ceil(lineHeight * 1.1f);
        case Kind::Gap: return std::ceil(lineHeight * 0.4f);
        default: return lineHeight;
        }
    };
    auto formatOf = [&](Kind kind) {
        return kind == Kind::Title ? titleFormat.Get() : kind == Kind::Hint ? hintFormat.Get() : textFormat.Get();
    };

    std::vector<ComPtr<IDWriteTextLayout>> layouts(lines.size()), valueLayouts(lines.size());
    float textWidth = 0.0f, labelWidth = 0.0f, contentHeight = 0.0f;
    for (size_t i = 0; i < lines.size(); ++i)
    {
        const OsdLine& line = lines[i];
        const float h = rowHeight(line.kind);
        contentHeight += h;
        if (line.kind == Kind::Gap)
            continue;
        hr = m_dwrite->CreateTextLayout(line.text.c_str(), static_cast<UINT32>(line.text.size()), formatOf(line.kind), 100000.0f, h, &layouts[i]);
        if (FAILED(hr))
        {
            error = L"OSD text layout: " + HrText(hr);
            return false;
        }
        DWRITE_TEXT_METRICS metrics{};
        layouts[i]->GetMetrics(&metrics);
        if (line.kind == Kind::Param)
            labelWidth = std::max(labelWidth, metrics.widthIncludingTrailingWhitespace);
        else
            textWidth = std::max(textWidth, metrics.widthIncludingTrailingWhitespace);
    }
    labelWidth = std::ceil(labelWidth);
    const float contentWidth = std::ceil(std::max(textWidth, labelWidth > 0.0f ? labelWidth + barGap + minBarWidth : 0.0f));
    const float barWidth = contentWidth - labelWidth - barGap;  // the bars fill the panel
    for (size_t i = 0; i < lines.size(); ++i)
    {
        if (lines[i].kind != Kind::Param)
            continue;
        hr = m_dwrite->CreateTextLayout(lines[i].value.c_str(), static_cast<UINT32>(lines[i].value.size()), valueFormat.Get(), barWidth,
                                        rowHeight(Kind::Param), &valueLayouts[i]);
        if (FAILED(hr))
        {
            error = L"OSD text layout: " + HrText(hr);
            return false;
        }
    }
    // layout size (drawing coordinates) and texture size (squeezed by xScale)
    xScale = std::clamp(xScale, 0.1f, 4.0f);
    const unsigned width = static_cast<unsigned>(std::ceil(contentWidth + 2.0f * padding));
    const unsigned height = static_cast<unsigned>(std::ceil(contentHeight + 2.0f * padding));
    const unsigned textureWidth = std::max(1u, static_cast<unsigned>(std::ceil(width * xScale)));
    if ((textureWidth != m_width || height != m_height || !m_target) && !CreateTarget(textureWidth, height, error))
        return false;

    ComPtr<ID2D1SolidColorBrush> panel, border, text, title, hint, highlight, barBack, barFill, barFillSelected, value;
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.8f), &panel);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.5f, 0.5f, 0.5f, 1.0f), &border);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.92f, 0.92f, 0.92f, 1.0f), &text);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.45f, 0.75f, 1.0f, 1.0f), &title);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.62f, 0.62f, 0.62f, 1.0f), &hint);
    m_target->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f), &highlight);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.16f, 0.16f, 0.16f, 1.0f), &barBack);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.2f, 0.36f, 0.58f, 1.0f), &barFill);
    m_target->CreateSolidColorBrush(D2D1::ColorF(0.25f, 0.5f, 0.85f, 1.0f), &barFillSelected);
    m_target->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &value);
    if (!panel || !border || !text || !title || !hint || !highlight || !barBack || !barFill || !barFillSelected || !value)
    {
        error = L"OSD brushes could not be created.";
        return false;
    }

    m_target->BeginDraw();
    m_target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    m_target->SetTransform(D2D1::Matrix3x2F::Scale(static_cast<float>(textureWidth) / width, 1.0f));
    const float stroke = std::max(1.0f, std::round(fontSize / 14.0f));
    const D2D1_ROUNDED_RECT box{ D2D1::RectF(stroke, stroke, width - stroke, height - stroke), padding * 0.5f, padding * 0.5f };
    m_target->FillRoundedRectangle(box, panel.Get());
    m_target->DrawRoundedRectangle(box, border.Get(), stroke);

    float y = padding;
    for (size_t i = 0; i < lines.size(); ++i)
    {
        const OsdLine& line = lines[i];
        const float h = rowHeight(line.kind);
        if (line.kind == Kind::Param)
        {
            if (line.selected)
            {
                const float r = h * 0.2f;
                m_target->FillRoundedRectangle({ D2D1::RectF(padding * 0.4f, y, width - padding * 0.4f, y + h), r, r }, highlight.Get());
            }
            m_target->DrawTextLayout(D2D1::Point2F(padding, y), layouts[i].Get(), line.selected ? title.Get() : text.Get());

            const float x0 = padding + labelWidth + barGap;
            const float barHeight = std::round(h * 0.72f);
            const float top = y + std::round((h - barHeight) / 2.0f);
            const D2D1_RECT_F bar = D2D1::RectF(x0, top, x0 + barWidth, top + barHeight);
            const float radius = barHeight * 0.25f;
            m_target->FillRoundedRectangle({ bar, radius, radius }, barBack.Get());
            const float from = x0 + barWidth * std::clamp(std::min(line.origin, line.bar), 0.0f, 1.0f);
            const float to = x0 + barWidth * std::clamp(std::max(line.origin, line.bar), 0.0f, 1.0f);
            if (to - from >= 0.5f)
            {
                // clip the fill to the rounded bar
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                ComPtr<ID2D1Layer> layer;
                m_d2d->CreateRoundedRectangleGeometry({ bar, radius, radius }, &clip);
                m_target->CreateLayer(&layer);
                if (clip && layer)
                    m_target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
                m_target->FillRectangle(D2D1::RectF(from, top, to, top + barHeight), line.selected ? barFillSelected.Get() : barFill.Get());
                if (clip && layer)
                    m_target->PopLayer();
            }
            // mark of the default value: short ticks at the top and bottom edge, the value text stays clear
            const float mark = std::round(x0 + barWidth * std::clamp(line.origin, 0.0f, 1.0f));
            const float tick = std::round(barHeight * 0.22f);
            m_target->DrawLine(D2D1::Point2F(mark, top), D2D1::Point2F(mark, top + tick), border.Get(), stroke * 2.0f);
            m_target->DrawLine(D2D1::Point2F(mark, top + barHeight - tick), D2D1::Point2F(mark, top + barHeight), border.Get(), stroke * 2.0f);
            m_target->DrawRoundedRectangle({ bar, radius, radius }, line.selected ? title.Get() : border.Get(), stroke);
            m_target->DrawTextLayout(D2D1::Point2F(x0, y), valueLayouts[i].Get(), value.Get());
        }
        else if (line.kind != Kind::Gap)
        {
            ID2D1Brush* brush = line.kind == Kind::Title ? title.Get() : line.kind == Kind::Hint ? hint.Get() : text.Get();
            m_target->DrawTextLayout(D2D1::Point2F(padding, y), layouts[i].Get(), brush);
        }
        y += h;
    }
    hr = m_target->EndDraw();
    if (FAILED(hr))
    {
        error = L"OSD drawing failed: " + HrText(hr);
        m_target.Reset();  // recreated on the next call (e.g. after D2DERR_RECREATE_TARGET)
        return false;
    }
    return true;
}
