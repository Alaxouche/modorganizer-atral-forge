#ifndef MODORGANIZER_THEMEFIXES_INCLUDED
#define MODORGANIZER_THEMEFIXES_INCLUDED

class QApplication;

// Two places where a theme does not reach on Windows, fixed for every window of the
// process (MO2's own and the plugins'). Both are on by default; Settings > Theme turns
// them off. Implemented in moapplication.cpp.
namespace themefixes
{

// Title bars: each top-level window's title bar takes the window and text colors of the
// window's palette (Windows 11 colors the bar; Windows 10 2004 and later only switch it
// to dark when the window is dark). Other systems, Wine included, ignore the request.
void setTitleBars(bool on);

// Command link buttons (the large buttons of MO2's task dialogs): the windowsvista style
// paints their text dark blue, blue when hovered, fading between colors, whatever the
// theme. With a theme whose button text is lighter than the button, the text is drawn
// in the theme's button text color instead.
void setCommandLinks(bool on);
bool commandLinks();

// installs what follows the windows of the application; called once
void install(QApplication& app);

}  // namespace themefixes

#endif  // MODORGANIZER_THEMEFIXES_INCLUDED
