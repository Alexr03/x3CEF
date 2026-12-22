// Between the parts of x3CEF.dll: core.cpp (the interface, the browser), draw.cpp (the frame), input.cpp.
#pragma once

#include "shared.hpp"

#include <windows.h>

void say(const char* format, ...); // a line in x3cef.log

// core.cpp
extern Shared* g_shared;
void to_browser(std::string message); // from wire(); any thread

void leave_screen(); // the player wants out of the screen in the world that has focus

// draw.cpp
bool draw_start();                // hooks the making of swap chains
bool draw_card(LUID& card);       // the graphics card the game draws with, once known
void draw_follow();               // often: opens the browser's textures when it has made new ones
void draw_browser_gone();         // lets go of them
void draw_report(double seconds); // logs what it cost since the last time
void draw_cursor_shape(int shape);

// screens.cpp, on the mod's tick
bool screens_start(); // false on a build of the game it does not know
void screen_remove(const std::string& name);
int screen_make(const std::string& name, int width, int height); // its number, 0 for none
void screen_tick(const char* name);

// input.cpp
void input_start();
// What the page in front has. A screen in the world is given by its number and size; 0 is the page over the game.
void input_focus(bool keyboard, bool cursor, bool keep, int screen, int width, int height);
bool input_cursor(float& x, float& y);                 // in the page's pixels; false when no page over the game has the mouse
bool input_screen_cursor(int screen, int& x, int& y); // the same for a screen
