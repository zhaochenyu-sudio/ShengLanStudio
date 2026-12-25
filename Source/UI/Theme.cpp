#include "Theme.h"

namespace sl::ui
{
    juce::Font font(float height, bool bold)
    {
        return juce::Font(juce::FontOptions("Microsoft YaHei UI", height, bold ? juce::Font::bold : juce::Font::plain));
    }

    juce::Font monoFont(float height)
    {
        return juce::Font(juce::FontOptions("Consolas", height, juce::Font::plain));
    }

    StudioLookAndFeel::StudioLookAndFeel()
    {
        setColour(juce::ResizableWindow::backgroundColourId, panel());
        setColour(juce::DocumentWindow::textColourId, text());
        setColour(juce::TextButton::buttonColourId, panel3());
        setColour(juce::TextButton::buttonOnColourId, accent());
        setColour(juce::TextButton::textColourOffId, text());
        setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        setColour(juce::ComboBox::backgroundColourId, panel2());
        setColour(juce::ComboBox::textColourId, text());
        setColour(juce::ComboBox::outlineColourId, stroke());
        setColour(juce::ComboBox::arrowColourId, dim());
        setColour(juce::PopupMenu::backgroundColourId, panel2());
        setColour(juce::PopupMenu::textColourId, text());
        setColour(juce::PopupMenu::highlightedBackgroundColourId, accent().withAlpha(0.35f));
        setColour(juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
        setColour(juce::PopupMenu::headerTextColourId, dim());
        setColour(juce::Label::textColourId, text());
        setColour(juce::TextEditor::backgroundColourId, bg());
        setColour(juce::TextEditor::textColourId, text());
        setColour(juce::TextEditor::outlineColourId, stroke());
        setColour(juce::TextEditor::focusedOutlineColourId, accent());
        setColour(juce::TextEditor::highlightColourId, accent().withAlpha(0.45f));
        setColour(juce::TextEditor::highlightedTextColourId, juce::Colours::white);
        setColour(juce::CaretComponent::caretColourId, accent());
        setColour(juce::Slider::backgroundColourId, panel3());
        setColour(juce::Slider::trackColourId, accent());
        setColour(juce::Slider::thumbColourId, text());
        setColour(juce::Slider::textBoxTextColourId, text());
        setColour(juce::Slider::textBoxBackgroundColourId, panel2());
        setColour(juce::Slider::textBoxOutlineColourId, stroke());
        setColour(juce::ScrollBar::thumbColourId, panel3().brighter(0.35f));
        setColour(juce::ScrollBar::backgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::ListBox::backgroundColourId, panel());
        setColour(juce::ListBox::textColourId, text());
        setColour(juce::AlertWindow::backgroundColourId, panel());
        setColour(juce::AlertWindow::textColourId, text());
        setColour(juce::AlertWindow::outlineColourId, stroke());
        setColour(juce::TabbedComponent::backgroundColourId, panel());
        setColour(juce::TabbedComponent::outlineColourId, stroke());
        setColour(juce::TabbedButtonBar::tabOutlineColourId, stroke());
        setColour(juce::TabbedButtonBar::tabTextColourId, dim());
        setColour(juce::TabbedButtonBar::frontTextColourId, text());
        setColour(juce::ToggleButton::textColourId, text());
        setColour(juce::ToggleButton::tickColourId, accent());
        setColour(juce::ToggleButton::tickDisabledColourId, dim2());
    }

    void StudioLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour& backgroundColour,
                                                 bool highlighted, bool down)
    {
        auto r = b.getLocalBounds().toFloat().reduced(0.5f);
        auto base = b.getToggleState() ? b.findColour(juce::TextButton::buttonOnColourId) : backgroundColour;
        if (b.isEnabled() == false) base = base.withMultipliedAlpha(0.4f);
        if (highlighted) base = base.brighter(0.10f);
        if (down) base = base.darker(0.12f);
        g.setColour(base);
        g.fillRoundedRectangle(r, 3.5f);
        g.setColour(b.getToggleState() ? accent().withAlpha(0.75f) : stroke());
        g.drawRoundedRectangle(r, 3.5f, 1.0f);
    }

    void StudioLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& b, bool, bool)
    {
        g.setFont(font(juce::jmin(12.5f, (float)b.getHeight() * 0.44f), false));
        g.setColour(b.isEnabled() ? (b.getToggleState() ? juce::Colours::white : b.findColour(juce::TextButton::textColourOffId)) : dim2());
        g.drawFittedText(b.getButtonText(), b.getLocalBounds().reduced(4, 0), juce::Justification::centred, 1);
    }

    void StudioLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height, bool, int, int, int, int, juce::ComboBox& box)
    {
        auto r = juce::Rectangle<float>(0, 0, (float)width, (float)height).reduced(0.5f);
        g.setColour(box.findColour(juce::ComboBox::backgroundColourId));
        g.fillRoundedRectangle(r, 3.5f);
        g.setColour(box.hasKeyboardFocus(false) ? accent() : stroke());
        g.drawRoundedRectangle(r, 3.5f, 1.0f);
        juce::Path p;
        const float cx = width - 15.0f, cy = height * 0.5f;
        p.addTriangle(cx - 4.0f, cy - 2.0f, cx + 4.0f, cy - 2.0f, cx, cy + 3.0f);
        g.setColour(dim());
        g.fillPath(p);
    }

    juce::Font StudioLookAndFeel::getComboBoxFont(juce::ComboBox&) { return font(13.0f); }
    juce::Font StudioLookAndFeel::getPopupMenuFont() { return font(13.5f); }

    void StudioLookAndFeel::drawPopupMenuBackground(juce::Graphics& g, int width, int height)
    {
        g.fillAll(panel2());
        g.setColour(stroke());
        g.drawRect(0, 0, width, height);
    }

    int StudioLookAndFeel::getSliderThumbRadius(juce::Slider&) { return 6; }

    void StudioLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                                             float sliderPos, float, float,
                                             juce::Slider::SliderStyle style, juce::Slider& slider)
    {
        const bool horizontal = style == juce::Slider::LinearHorizontal || style == juce::Slider::LinearBar;
        auto bounds = juce::Rectangle<float>((float)x, (float)y, (float)width, (float)height);
        if (horizontal)
        {
            auto track = juce::Rectangle<float>((float)x + 5.0f, bounds.getCentreY() - 2.0f, (float)width - 10.0f, 4.0f);
            g.setColour(panel3());
            g.fillRoundedRectangle(track, 2.0f);
            if (sliderPos > track.getX())
            {
                g.setColour(slider.findColour(juce::Slider::trackColourId));
                g.fillRoundedRectangle(juce::Rectangle<float>(track.getX(), track.getY(), juce::jlimit(0.0f, track.getWidth(), sliderPos - track.getX()), 4.0f), 2.0f);
            }
            const float thumbW = 7.0f;
            auto thumb = juce::Rectangle<float>(sliderPos - thumbW * 0.5f, bounds.getCentreY() - 6.5f, thumbW, 13.0f);
            g.setColour(slider.findColour(juce::Slider::thumbColourId));
            g.fillRoundedRectangle(thumb, 2.0f);
        }
        else
        {
            auto track = juce::Rectangle<float>(bounds.getCentreX() - 2.0f, (float)y + 5.0f, 4.0f, (float)height - 10.0f);
            g.setColour(panel3());
            g.fillRoundedRectangle(track, 2.0f);
            if (sliderPos < track.getBottom())
            {
                g.setColour(slider.findColour(juce::Slider::trackColourId));
                g.fillRoundedRectangle(juce::Rectangle<float>(track.getX(), juce::jmax(track.getY(), sliderPos), 4.0f, juce::jmin(track.getBottom() - sliderPos, track.getHeight())), 2.0f);
            }
            auto thumb = juce::Rectangle<float>(bounds.getCentreX() - 11.0f, sliderPos - 8.0f, 22.0f, 16.0f);
            g.setColour(slider.findColour(juce::Slider::thumbColourId));
            g.fillRoundedRectangle(thumb, 4.0f);
            g.setColour(panel());
            g.fillRect(thumb.getCentreX() - 5.0f, thumb.getCentreY() - 0.75f, 10.0f, 1.5f);
        }
    }

    void StudioLookAndFeel::drawScrollbar(juce::Graphics& g, juce::ScrollBar&, int x, int y, int width, int height,
                                          bool isScrollbarVertical, int thumbStartPosition, int thumbSize,
                                          bool isMouseOver, bool isMouseDown)
    {
        g.setColour(panel3().withAlpha(isMouseOver ? 0.85f : 0.55f));
        if (isScrollbarVertical)
            g.fillRoundedRectangle((float)x + 2.0f, (float)thumbStartPosition, (float)width - 4.0f, (float)thumbSize, 3.0f);
        else
            g.fillRoundedRectangle((float)thumbStartPosition, (float)y + 2.0f, (float)thumbSize, (float)height - 4.0f, 3.0f);
        juce::ignoreUnused(isMouseDown);
    }

    void StudioLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                                             float pos, float startAngle, float endAngle, juce::Slider& slider)
    {
        auto b = juce::Rectangle<float>((float)x, (float)y, (float)width, (float)height).reduced(4.0f);
        auto radius = juce::jmin(b.getWidth(), b.getHeight()) * 0.5f;
        auto centre = b.getCentre();
        auto angle = startAngle + pos * (endAngle - startAngle);
        juce::Path arc;
        arc.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, startAngle, endAngle, true);
        g.setColour(panel3());
        g.strokePath(arc, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        arc.clear();
        arc.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, startAngle, angle, true);
        g.setColour(slider.findColour(juce::Slider::trackColourId));
        g.strokePath(arc, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        auto thumb = centre.getPointOnCircumference(radius - 1.0f, angle);
        g.setColour(slider.findColour(juce::Slider::thumbColourId));
        g.fillEllipse(juce::Rectangle<float>(8.0f, 8.0f).withCentre(thumb));
    }
}