#pragma once
#include <JuceHeader.h>

namespace sl::ui
{
    inline juce::Colour bg()        { return juce::Colour(0xff0e0f11); }
    inline juce::Colour panel()     { return juce::Colour(0xff17181b); }
    inline juce::Colour panel2()    { return juce::Colour(0xff1e2024); }
    inline juce::Colour panel3()    { return juce::Colour(0xff272a2f); }
    inline juce::Colour stroke()    { return juce::Colour(0xff343840); }
    inline juce::Colour accent()    { return juce::Colour(0xff6b9bd2); }
    inline juce::Colour accent2()   { return juce::Colour(0xff9184c8); }
    inline juce::Colour teal()      { return juce::Colour(0xff5ca8a8); }
    inline juce::Colour green()     { return juce::Colour(0xff63b37f); }
    inline juce::Colour amber()     { return juce::Colour(0xffc6a25c); }
    inline juce::Colour red()       { return juce::Colour(0xffc96865); }
    inline juce::Colour pink()      { return juce::Colour(0xffc47a91); }
    inline juce::Colour text()      { return juce::Colour(0xffe2e4e8); }
    inline juce::Colour dim()       { return juce::Colour(0xff9298a2); }
    inline juce::Colour dim2()      { return juce::Colour(0xff606670); }

    juce::Font font(float height, bool bold = false);
    juce::Font monoFont(float height);

    class StudioLookAndFeel : public juce::LookAndFeel_V4
    {
    public:
        StudioLookAndFeel();
        void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour,
                                  bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
        void drawButtonText(juce::Graphics&, juce::TextButton&, bool shouldDrawButtonAsHighlighted,
                            bool shouldDrawButtonAsDown) override;
        void drawComboBox(juce::Graphics&, int width, int height, bool isButtonDown,
                          int buttonX, int buttonY, int buttonW, int buttonH, juce::ComboBox&) override;
        juce::Font getComboBoxFont(juce::ComboBox&) override;
        juce::Font getPopupMenuFont() override;
        void drawPopupMenuBackground(juce::Graphics&, int width, int height) override;
        void drawLinearSlider(juce::Graphics&, int x, int y, int width, int height,
                              float sliderPos, float minSliderPos, float maxSliderPos,
                              juce::Slider::SliderStyle, juce::Slider&) override;
        int getSliderThumbRadius(juce::Slider&) override;
        void drawScrollbar(juce::Graphics&, juce::ScrollBar&, int x, int y, int width, int height,
                           bool isScrollbarVertical, int thumbStartPosition, int thumbSize,
                           bool isMouseOver, bool isMouseDown) override;
        void drawRotarySlider(juce::Graphics&, int x, int y, int width, int height, float sliderPosProportional,
                              float rotaryStartAngle, float rotaryEndAngle, juce::Slider&) override;
    };

    // 通用小工具
    inline void drawCard(juce::Graphics& g, juce::Rectangle<float> r, float radius = 4.0f,
                         juce::Colour fill = panel(), juce::Colour border = stroke())
    {
        g.setColour(fill);
        g.fillRoundedRectangle(r, radius);
        g.setColour(border.withAlpha(0.85f));
        g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
    }

    inline juce::String fmtTime(double seconds)
    {
        if (seconds < 0) seconds = 0;
        const int total = (int)seconds;
        const int m = total / 60, s = total % 60;
        const int ms = (int)((seconds - total) * 1000.0);
        return juce::String(m).paddedLeft('0', 2) + ":" + juce::String(s).paddedLeft('0', 2) + "." + juce::String(ms / 10).paddedLeft('0', 2);
    }
}