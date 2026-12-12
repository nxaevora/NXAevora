<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright 2026 the NXAevora contributors -->

# Engine menu design

This document is the design of the engine menu, the in-game user interface of NXAevora Engine. It tells the scope, the frame, the theme, the components, the motion, the fades, the scrolling, the ImGui rules and the migration. It is for contributors who build the menu or change its look.

The base of the menu is Dear ImGui 1.93.0 with its own Material Design 3 (MD3) widgets. RmlUi was dropped as the UI base. An accepted standalone mockup is the source of the design. All sizes in this document are pixels at 1080p, unless a rule says otherwise. The theme scale multiplies each one (section 5).

## 1. Scope

The engine menu holds all the screens of the in-game UI:
- the settings of the game, the display, the graphics, the performance, the mouse and the keyboard,
- the controller map,
- the on-screen controls setup,
- the save states,
- the stats and the showcase on and off,
- the exit, on the Game page.

The engine menu is the only in-game menu. It has one shell for all these functions.

The toasts, the shader prepare screen, the on-screen controls drawing and the fatal screen are not parts of the menu. The engine ImGui frame draws them with the MD3 widgets. The fatal screen (the C2 error page) uses a second Dear ImGui context of its own, so it draws apart from the engine UI.

The performance overlay (the setting `stats`), the input display (the setting `showcase`) and the HUD are not parts of the menu. They are ImGui windows in the MD3 style of the menu, and `engine/src/nx/gpu/vk/debug_overlays.cpp` draws them. They take no input, and they fade out while the menu is open.

NXAevora Engine has no start GUI. The CLI is the only start path until the launcher (phase 11). The menu has no UI sounds.

Mods and cheats are not in the menu. Until the launcher, they are set with the CLI and in the settings file. There is no in-game toggle for them.

## 2. Open and close

The menu opens with these inputs:
- the **F2** key, in every input mode,
- the **Back** key of a keyboard, in the Keyboard and mouse mode. It is the key that SDL names `SDLK_AC_BACK`, not Esc,
- the **Guide** button of a gamepad, in the Controller mode. On a console, this button is the Home button,
- the **Home** button of the on-screen controls.

The Home key of a keyboard does not open the menu, and the Back button of a gamepad does not open it either. The open inputs work while a popup or a dialog is open.

The menu has full navigation with a gamepad and with a keyboard. Esc and the B button of a gamepad close the menu. They do not close it while a popup is open or while text is being edited.

## 3. Frame

The menu is one full-screen panel with square corners. The panel has four parts:
- a top bar with the title,
- a navigation rail at the left,
- the page area,
- a bottom bar with the input hints.

The title is the Material Symbols Rounded `build` icon (U+F8CD), then the text "Engine menu".

The bottom bar shows the input hints of the last input device. The hints change when the device changes. A restart mark (Material Symbols Rounded `refresh`, U+E5D5) stands before a setting that applies after a restart.

The frame sizes:

| Part | Size |
|---|---|
| Top bar height | `kTopBarHeightPx` = 64 |
| Navigation rail width | `kRailWidthPx` = 112 |
| Bottom bar height | `kBottomBarHeightPx` = 52 |
| Panel padding | `kPanelPaddingPx` = 24 |
| Gap between the title icon and the title text | `kTitleIconGapPx` = 8 |
| Panel content slide on open and close | `kPanelSlidePx` = 16 |
| Page content slide on a page change | `kPageSlidePx` = 16 |

The top bar holds the close button at the right. The close button is an icon button of `kButtonHeightPx` = 36 square.

The bottom bar hint groups use these sizes:

| Part | Size |
|---|---|
| Hint glyph height | `kHintGlyphHeightPx` = 24 |
| Hint glyph padding | `kHintGlyphPaddingPx` = 8 |
| Hint glyph gap | `kHintGlyphGapPx` = 8 |
| Hint group gap | `kHintGroupGapPx` = 24 |

## 4. Rail pages

The navigation rail has these pages, in this order:
1. Game
2. Display
3. Visuals
4. Graphics
5. Performance
6. Mouse
7. Keyboard
8. Controllers
9. On-screen controls
10. Debug
11. About

Each rail item has an icon and a label. A selected item has a pill indicator behind the icon.

The game software keyboard is its own centered dialog. It is not a rail page. Its parts and rules are in [Software keyboard dialog](#software-keyboard-dialog).

### Page change and focus

The navigation rail takes no focus. Its items cannot take the nav focus, so the arrow keys and the D-pad never move into the rail. A page changes in one of three ways:
- LB and RB on a gamepad, which go to the next and the previous page,
- Ctrl+Tab on a keyboard, and Ctrl+Shift+Tab for the previous page,
- a click on a rail item, which opens that page.

LB, RB and Ctrl+Tab wrap around, from the last page to the first and back. After each page change, the rail scrolls to keep the selected item fully visible (section 10).

When a page opens, its first enabled item takes the nav focus. A page change while a field is being edited commits the field first, as the number field rules below say.

### Game page

The Game page is the first page of the rail. The Game card has six rows: Title, Version, Title ID, Content, Play time and Build. The title is the module's title, or the program's name. The title ID has 16 upper-case hexadecimal digits. Content lists the update and the DLCs, or "Base game". Play time is the guest time since the start, as `H:MM:SS`. Build is the engine build line. A value that is not known shows "Unknown". Below the Game card come the Save states card (see below) and then the Pause switch, which does what the Pause key does, with the paused mark in the window title. The Exit button opens a confirm dialog with the focus on Cancel. Exit ends the game, as the legacy menu's Exit did. Pause and Exit are requests to the frontend's loop. The Input card comes last on the page. It holds the row Input mode, which [Input mode](#input-mode) describes.

### Save states card

The Save states card lists the save state slots. The first row is the Auto slot (slot 0), and the rows after it are slot 1 up to the value of `state_slots`. A row has the slot's thumbnail, its name ("Auto" or "Slot N") and a second line. The second line holds the date and the play time when the slot has a state, "Empty" when it has none, or the reason that it cannot load, in the error colour. A click or a press on a row selects that slot, and the buttons act on the selected slot.

Below the rows are the Save, Load and Delete buttons. The Auto slot has no Save button, because the runtime writes that slot before a load. Delete is enabled for a used slot. Load is enabled for a used slot with no reason that it cannot load, and only on a host that can load a save state (see the last part of this section). Below the buttons are a hint line for F7, F8 and F9, the Slots row (`state_slots`) and the Auto backup row (`state_auto_backup`).

Save runs at once. Load and Delete open a dialog with the focus on Cancel, so a stray press does nothing. The Load dialog is titled "Load Auto?" or "Load Slot N?". Its body says that the game goes back to that point. When `state_auto_backup` is on and the slot is not the Auto slot, the body also says that the Auto slot first keeps the current game. The Delete dialog is titled "Delete Auto?" or "Delete Slot N?" and says that the delete cannot be undone. Confirm sends the request.

The list is built by the runtime on the frontend's thread. `state_poll` runs in the frontend's loop (`engine/src/nx/runtime/main.c`). It reads the headers and thumbnails of the state files and publishes the list under `ui_lock`. The card runs on the renderer's thread. Each frame it calls `EngineMenuStateSlotsCopy`, which calls `state_slots_copy` and copies the list only when the list's generation changed, so the page keeps its own buffers. The card's requests (`EngineMenuStateRequest`) and its refresh (`EngineMenuStateRefresh`) can come from the renderer's thread. The frontend's thread runs them at its next `state_poll`. The list is read again when the card first draws, when the `state_slots` value changes, and after each save, load or delete.

A load closes the engine menu on the frontend's thread before the load runs, so the game shows when it goes back. F8 does the same with an open menu, and a refused load closes it too.

The thumbnails are one RGBA8 image of 1920 by 1080 pixels in `engine/src/nx/gpu/vk/imgui.c`. It has 6 columns and 6 rows of cells, and each cell is 320 by 180 pixels (`ENGINE_MENU_THUMB_COLUMNS`, `ENGINE_MENU_THUMB_ROWS`, `STATE_THUMB_W`, `STATE_THUMB_H`). A cell's index is its slot's index. A used slot with a thumbnail marks its cell dirty when the list changes. The frame copies the dirty cells into the image before the ImGui draw data samples it. A cell that the frame's staging buffer cannot hold waits for a later frame. The image is made at the first row. When it cannot be made, the rows draw an outline in place of each picture. A new swapchain removes the image, and the cells are copied again into the next one.

A host can load a save state only when `mem_restore_supported` is 1. That needs the alias pool, which the host must have and the `alias_pool` setting must allow. On Windows `plat_alias_init` says -1, so the Load button is disabled there, and F8 shows a message. The Save and Delete buttons work on Windows.

### Input mode

The Input card holds the row Input mode, for the setting `input_mode`. The row has three values: Auto (0), Keyboard and mouse (1) and Controller (2). Auto is the default. A change of the value applies at once, so the row has no restart mark.

Auto picks a mode once, at the start of the run. It picks Controller when a gamepad has a player slot at that time, and Keyboard and mouse otherwise. A gamepad that connects or disconnects later does not change the mode. When the value changes, the mode is resolved again.

Each mode takes this input:
- Keyboard and mouse: the keys and the mouse work in the game and in the engine menu. The gamepad has no effect in either.
- Controller: the gamepad works in the game and in the engine menu. The keys and the mouse have no effect in either (the next paragraph names the exception), and the pointer is hidden. Holding Alt shows the pointer, for display only.

In Controller mode, the engine menu and the software keyboard dialog take the keys and the mouse while no gamepad has a player slot. This keeps a way back to Keyboard and mouse mode. The pointer shows in the menu during that time.

The engine hotkeys, such as F2, and the touch screen work in every mode, and Esc closes the engine menu in every mode. The bottom bar of the menu shows the hints of the mode: the gamepad hints in Controller mode while a gamepad has a player slot, and the keyboard hints otherwise. At a change of the mode, every key and button that is held is released.

### Display, Visuals, Graphics and Performance pages

The Display, Visuals, Graphics and Performance pages show the rows of the settings model. The model is generated from `engine/src/nx/runtime/settings.txt`, and the engine menu and the command line read the same model. The Display page shows the rows of its table in their order, in one card. The Visuals, Graphics and Performance pages draw their rows in cards by group, as the next paragraph describes. A page reads at most 64 rows of its table.

A settings row can have a group title, which is the `group` line of its setting in `settings.txt`. A page draws one card for each run of shown rows that have the same group title, and the card shows the title at its top. A row with no group title joins the card of the row before it. The Visuals page has the cards Colour grading, Ambient occlusion, Subsurface scattering and Volumetric fog. The Graphics page has the cards Image, Anti-aliasing and upscaling, and Presentation and video. A hidden row (see the Upscaler rows below) starts and ends no card.

The Graphics page has the row Anti-aliasing, for the setting `anti_aliasing`. Its values are Off (0), FXAA (1), SMAA (2) and TAA (3). FXAA and SMAA are present-time passes. TAA is the engine's temporal anti-aliasing, which is described in [temporal-anti-aliasing.md](temporal-anti-aliasing.md). TAA is exclusive with FXAA and SMAA, so the row runs one of them at most. The setting has the startup flag, so a change applies at the next start, and the row shows the restart mark. When the row is TAA, the engine sets the TAA switches that [temporal-anti-aliasing.md](../engine/temporal-anti-aliasing.md) lists. An active upscaler (see the Upscaler row below) sets most of them too, also when the row is Off, FXAA or SMAA, as the same document describes. The environment wins for each switch. The Display card of the Debug page and the performance overlay show "TAA" for value 3. If the environment sets `SNX_ARCEUS_TEMPORAL` to a value other than `taa`, the scene gets no anti-aliasing, because TAA runs no present pass.

The Graphics page has the row Upscaler, for the setting `upscaler`. Its values are Off (0), DLSS (1), FSR (2), XeSS (3) and Spatial (4). Off is the default. DLSS is greyed out in this build, so it cannot be picked, and a saved DLSS value counts as Off. A run logs one `arceus-graphics:` line for it. FSR, XeSS and Spatial scale the scene up to the render resolution, and Spatial is the engine's own scaler. [ai-upscaling.md](ai-upscaling.md) describes the upscalers and the switches that the row sets. The setting has the startup flag, so a change applies at the next start, and the row shows the restart mark. The row shows only when the Anti-aliasing row is TAA. Hiding a row leaves its value as it is.

The Graphics page has the row Upscaling quality, for the setting `upscaling_quality`. Its values are Native (0), Quality (1), Balanced (2), Performance (3) and Ultra Performance (4). Quality renders the scene at 2/3 of the render size, Balanced at 3/5 and Performance at 1/2, and the upscaler brings the picture back to the render size. Native gives no scale. Ultra Performance is greyed out in this build, so it cannot be picked, and a saved Ultra Performance value counts as Native. A run logs one `arceus-graphics:` line for it. A scale applies only while the Upscaler row is FSR, XeSS or Spatial. Then it also sets `SNX_ARCEUS_FIXED_RESOLUTION` to `1`. The fixed resolution is on by default, so Native does not turn it off. The switch rules are in [ai-upscaling.md](ai-upscaling.md). The row shows only when the Anti-aliasing row is TAA and the Upscaler row is not Off.

The scale also depends on the Render resolution row (`render_resolution`, with the choices 720p, 1080p, 1440p and 2160p). A scale is greyed out when the render size cannot take it. The scaled width and height must be whole numbers of pixels, and the larger texture of the spatial hand-over must have whole sizes too (`temporal_spatial_size` in `engine/src/nx/gpu/vk/temporal_spatial.h`). At 720p and 1440p only Performance can be picked. At 1080p and 2160p all three scales can be picked. This greying does not depend on the Upscaler row. A saved value that is greyed out counts as Native, and the saved setting stays. When the Upscaler row is not Off and `SNX_ARCEUS_SCENE_SCALE` is not set, a run logs one line that names the value and the render resolution, for example `arceus-graphics: Upscaling quality 1 (Quality) is not a scale the upscaler can take at 1440p; it counts as Native`.

Both rows apply at the next start. For each switch, a value that the environment sets wins over the row.

Each row takes its widget from the model alone. The first rule that matches picks the widget:

1. A row with presets is a dropdown.
2. An int from 0 to 1 whose words are Off and On is a switch, such as Shadows, Mouse invert Y and Volumetric fog. This rule comes before rule 3, so these words do not make a dropdown.
3. An int or a text row with words is a dropdown. A word list with `#` (a numeric entry) does not count as words, so `map_limit_mb` and `map_limit_files`, with the words `No limit|#`, get a number field.
4. An int from 0 to 1 without words is a switch.
5. An int whose range has at most 64 steps (`kSliderMaxSteps`) is a slider.
6. Any other int is a number field.
7. A text row without words is a text field. A text field starts, commits and cancels an edit as a number field does, but it takes any text and has no arrow-key steps. A value of 64 bytes or more is refused with a log line when the menu sets it. A text row whose buffer is larger than 1024 bytes (`kTextFieldMax`) has no field and shows only its supporting text, "Edit it in the .ini file".
8. A float row without presets is not drawn. No row of these two pages is a float row.

The model gives `heap_max_mb`, a text setting, as an int row, so it gets a number field (`NUMBER_TEXT` in `imgui_settings.c`).

A row whose setting applies at the next start shows the restart mark before its label. A row whose saved value differs from the running game shows "Saved. Applies after a restart." in place of its help text. A row that the command line holds is disabled, and a change of its value is not taken.

The Display page ends with the Reduce motion switch. The menu keeps the value of this switch in memory only, so the value is not saved.

The Performance page shows its rows in the cards of their groups, in the order of its table. It has no main rows and no Advanced section.

The `fps_limit` row is a dropdown of these presets: "Game's pace", 30, 60, 120, 144, 240 and "Unlimited". Its Custom entry takes any value from 10 to 1000. When the value is not one of the presets, the row shows Custom and a number field below the dropdown. The field also shows when the user picks Custom, even if the value is a preset. Picking a preset hides the field and sets the value.

The right part is 240 wide (`kRightWidthComboPx`) for a dropdown, 240 wide (`kRightWidthNumberPx`) for a number field and 280 wide (`kRightWidthSliderPx`) for a slider. The right part of a row with a Custom field is as high as two dropdowns and the item spacing between them.

A number field edits as follows:

- A click, Enter or A on a gamepad starts an edit. The field then holds the current value. Only digits go in, and Backspace removes the last digit.
- Enter, or a loss of focus, commits the edit. A whole number in the range of the row becomes the value. Any other text keeps the old value, and the outline and the text turn to the error color until the next edit starts.
- Esc or the B button of a gamepad cancels the edit. While an edit is open, these keys do not close the menu.
- A page change ends an open edit the same way as a loss of focus.
- A menu close cancels an open edit.
- With the nav focus on the field and no edit open, the arrow keys or the D-pad change the value by the step of the row, within the range, at once.

### Mouse, Keyboard and Controllers pages

The Mouse page shows all rows of the model page Mouse in model order, in the cards of their groups (Mouse look, Response and Native camera), as the [Display, Visuals, Graphics and Performance pages](#display-visuals-graphics-and-performance-pages) section describes.

The Keyboard page has no rows of the model. Its only setting, `keyboard_map`, is not drawn as a row, and the page shows the key bindings instead. The page has a section title, a help text and one row for each of the 24 buttons, with the keys that send the button. A key that is the default of its button has the mark (default) after it. Each row has the buttons Bind, None and Default. The Bind button shows Cancel during the capture of its row. The Default button is enabled only for a custom bind. A button "Reset all to the defaults" ends the list. When the command line sets `keyboard_map`, the list is disabled, and a line on the page says so.

Bind starts a wait for one key. The backend reads the key before ImGui does, so Esc cancels the wait and does not close the menu. A left click cancels the wait too, and the click does not press a button of the page. F1 to F12, Pause and Alt cannot be bound. A press of one of them is ignored and the wait goes on, except F2, which closes the menu and so ends the wait. A key without a name that `keyboard_map` can hold is refused, and the page shows a note. The rules that end a wait are in [Capture rules](#capture-rules). Bind is disabled while the menu is not open.

The Controllers page has three cards, from the top: Player, Settings and Button map.

The Player card has a dropdown with All players and Player 1 to Player 8. The item of a player shows the player's number and the name of its controller, or No controller when the player has none. A change of the item ends a capture that waits.

The Settings card shows the rows of the model page Controllers, in model order, for All players. For one player, it shows these rows instead:

- Swap A and B, with the values As All, Off and On, for `gamepad_pN_swap_ab`. The value -1 is As All.
- Rumble source, with the values As All and Own, for `gamepad_pN_rumble`. The value -10 is As All.
- Rumble, a slider from 0 to 100. It shows only when the source is Own.

A line under these rows says that the dead zone applies to all players.

The Button map card shows the map that the player uses. For All players, it is the map of every player, which `gamepad_map` sets. For one player, it is the player's own map when the player has one. Otherwise, the player uses the map of All players, and a line says so. A change of a player's map stores the map that the player uses, with the change, as the player's own map (`gamepad_pN_map`). When the player has an own map, the card shows the button Use the All map. It opens the dialog Use the All map?, with the focus on Cancel. The button Use All in that dialog deletes the own map, and the player uses the map of All players again.

The card has one row for each of the 16 console buttons, named by the button. The chip of a row names the control that sends the button now, or None when no control sends it. The chip names the four D-pad controls D-pad Up, D-pad Down, D-pad Left and D-pad Right, because the fonts of the menu have no glyph for the old arrow characters. Each row has two text buttons:

- Bind starts a capture of the row. While the row waits, the button reads Cancel, and the chip reads Press a button...
- Clear makes the control that sends the button send no button. It is disabled when the chip reads None.

A captured control sends the row's button. If another control sent that button, the two controls swap, so no button is lost (`snx_pad_map_assign`). For All players, the button Reset to the console's layout clears the every-player map. It is enabled only when the map is custom. When the command line sets `gamepad_map`, the All players rows and the reset are disabled, and a line on the page says so.

The Keyboard and Controllers pages are drawn in `engine/src/nx/gpu/vk/engine_menu_input.cpp`, which also owns the capture state of both pages. The pure rule of one event is `input_capture_decide` in `engine/src/nx/runtime/platform/input_capture.c`, with the host test `input_capture`. The backend calls it for each event in `engine/src/nx/runtime/platform/backend/sdl3.c`. The capture state rules and the chip and Clear rules of the Controllers page are pure too, with the host test `engine_menu`.

### Capture rules

A Bind starts a capture of its row. A new Bind replaces a capture that waits. The press or click that started a capture is not an event of that capture, so it cannot fill it or cancel it. A capture takes the events of one device, the keyboard or a gamepad. The backend decides each event as follows.

A gamepad capture takes these presses from any connected gamepad:
- a press of a button that has a control. That control becomes the row's control.
- a rise of the left or right trigger (LT or RT) past its threshold. A trigger that is held when the capture starts counts only after it is released and pressed again.

A gamepad capture consumes a press of a button that has no control, a stick that is past its dead zone, and a trigger that stays past its threshold. A consumed event reaches neither the menu nor the game, and while the capture waits, the pad poll gives the menu and the game no pad input either. A gamepad capture lets these events pass: a release of a button, a trigger or a stick that returns to rest, the Guide button, and a keyboard key other than Esc. The Guide button keeps its function, so a press that closes the menu also ends the capture. While a gamepad capture waits, a line under the rows says Press a gamepad button. Escape or a click cancels.

A keyboard capture takes the first key press that is not a repeat. A repeat is consumed, and the events of a gamepad pass to the menu. The reserved keys and F2 follow the rule of the Keyboard page above.

Esc on either device cancels a capture, and so does a left click. The click is consumed, so it does not press a button on the page. Neither the Esc nor the click is stored.

A capture also ends, without a bind, when:
- the Cancel button of its row is pressed,
- the page changes, or a frame passes in which the page is not drawn,
- a player is picked on the Controllers page,
- a popup or a dialog opens,
- the menu closes, by any path, or the ImGui windows are reset,
- the window loses the focus.

### On-screen controls page

The On-screen controls page has three cards. The first card, On-screen controls, holds seven rows for the settings `controls`, `touch`, `controls_scale`, `controls_opacity`, `controls_rel_center`, `controls_dpad_slide` and `controls_haptics`. Each row takes its label and help from `settings.txt`, and its widget from the model, as the settings pages do. None of these settings applies at the next start, so no row shows the restart mark.

The Layout card holds the button "Edit layout", the row `controls_snap` and the button "Reset layout". "Edit layout" closes the menu and starts the edit mode of the controls. In the edit mode, a control that is dragged moves, and a control that is tapped can be resized from the bar on top. The row `controls_snap` makes a dragged control land on a grid. The edit mode ends with the Done button of that bar, with Escape, or with Back, F2 or the Guide button of a gamepad. None of these inputs opens the menu again.

The start is refused while the loading screen shows, because the loading screen hides the controls. The menu then stays open, and one log line says why the start was refused.

"Reset layout" opens a confirm dialog with the focus on Cancel. The Reset button of the dialog calls `vpad_reset_layout`. Every control goes back to its default place and size, and every control is shown.

The Buttons card holds the row "All" and one switch for each of the 17 controls. The switches follow the order of `VPAD_CONTROLS` in `engine/src/nx/runtime/platform/vpad.c`. Each switch shows the row of its setting `controls_<ID>_shown`. The row "All" is on while every control is shown. A change of "All" sets every switch to the new value, and only the controls whose value changes are written.

The switches and the row "All" write through `vpad_ini` and then `vpad_store_shown`, under `ui_lock`. They do not use the backend's change queue. That queue holds 16 entries (`CHANGES_MAX` in `engine/src/nx/runtime/platform/backend/sdl3.c`), and one change of "All" writes 17 values.

### Software keyboard dialog

A game opens the software keyboard dialog when it asks the player for text. The dialog is modal and centred, and it is drawn with the MD3 widgets of the menu (section 6). The game gives the title, the body text, the guide text that shows in the empty field, the least and the most of the line, the label of the OK button, and whether the line is a password or only digits.

The dialog has these parts, from the top:
- the title and the body text,
- the text field, which holds the line. For a password, each character shows as a dot, and a button at the right of the field toggles between the dots and the text. Each open starts with the dots,
- the counter, which shows the length of the line in UTF-16 units against the game's most. After an OK that the game's least refused, the counter line reads "At least N characters" in the error colour, until the line reaches the least,
- the keys: a grid of four rows, with the digits 0 to 9 in the first row, and the letters, or the symbols after the layer key. Under the grid come Shift, the layer key (labelled 123 on the letters and abc on the symbols), Space, Backspace and the cursor keys. A line of digits gets a number pad instead, with the rows 1 2 3, 4 5 6, 7 8 9 and . 0 -, and a row with Backspace,
- the buttons Cancel and OK,
- the hint line, which follows the input mode.

The dialog opens with the focus on the key a, or on the key 1 in the number pad.

Each device types into the line this way:
- Physical keyboard: the typed characters, from the keyboard or an input method. Backspace, Delete, the arrow keys, Home and End edit the line. Enter gives the line, which is OK, and Esc cancels.
- Gamepad, in Controller mode: A presses the focused key or button, B deletes the character before the cursor, X types a space (not in a number line), Y toggles Shift, L and R move the cursor, and + (Start) gives the line. The D-pad moves the focus.
- Touch and the mouse: a tap or a click works on a key, a button or the text field. Touch works in every mode, and the mouse works in Keyboard and mouse mode.
- Ctrl+V: pastes the clipboard, in Keyboard and mouse mode, and in Controller mode while no gamepad has a player slot.

The rules of the line are these:
- The least: OK below the game's least is refused, and the dialog stays open.
- The most: a character that would take the line past the game's most is refused. The line counts UTF-16 units, as the game does, so a character from U+10000 on takes two units.
- Control characters: a control character, below U+0020 or DEL, is refused.
- Digits only: when the line is for digits, the physical keyboard and a paste take only the digits `0` to `9`. The number pad's `.` and `-` keys insert their character all the same.
- Paste: the clipboard text goes through the same rule as the typed text, one character at a time. A character that the rule refuses is left out, and the rest goes on.
- Clipboard thread: SDL3 reads the clipboard on the main thread only. The event poll of the window (`video_poll` in `engine/src/nx/runtime/platform/backend/sdl3.c`) reads the clipboard on a Ctrl+V, and it gives the text to the dialog with `imgui_input_push_text`. The dialog never reads the clipboard itself.

The hint line follows the input mode: Controller mode shows the gamepad hints, and Keyboard and mouse mode shows the Enter and Esc hints.

### Debug page

The Debug page shows its cards in this order:

1. Overlays: the rows of the performance overlay and the input display, and the corner of each.
2. Hardware: the GPU load, temperature and power, the video memory, the processor, the memory of the machine and the memory that the game takes. This card has no settings row.
3. Frame: the frames a second, the last frame's time, the longest frame time, a graph of the recent frame times and the costs of a frame. This card has no settings row.
4. Display: the window size, the game resolution, the scaling filter, the anti-aliasing, the frame limit and the V-sync mode. This card has no settings row.
5. Logs and IPC: the rows `log`, `log_max` and `auto_stub_ipc`.
6. Textures: the rows `native_astc`, `native_bc` and `native_etc2`.
7. Developer: a full-width row with the `expand_more` icon (Material Symbols Rounded, U+E5CF). The row starts closed, and it opens and closes the five cards below it: Recompiler and memory, Vulkan, NVN diagnostics, Macros, and Profilers and captures.

The labels of the rows come from the table in `engine/src/nx/gpu/vk/engine_menu_debug.cpp`. The table gives each row its card, and the page shows its label in place of the name in `settings.txt`. The rows of a card follow the order of the table.

The setting `imgui` has no row on this page. The showcase and the stats overlay rows are on this page and not on the Display page.

The Tracy rows (`tracy_profiler`, `tracy_sampling`, `tracy_port`, `tracy_capture_tool` and `tracy_open_trace`) show only in a build with `SNX_TRACY`. In another build the page skips them and logs nothing.

The rows use the same widget rules as the other settings pages (section 4).

The hardware values (the GPU, the video memory, the processor and the memory) are read only while the Debug page is on screen, or while the performance overlay (the setting `stats`) is at level Standard or Detailed. In other cases, no hardware read is requested.

### Performance overlay rows

The performance overlay (the setting `stats`) has four levels: Off (0), Minimal (1), Standard (2) and Detailed (3). This part describes the Detailed level, which `engine/src/nx/gpu/vk/debug_overlays.cpp` draws. Its parts come in this order from top to bottom:
- a header with the frames a second as a large number (28 px, `kPerfFpsLargePx`), the word FPS after it, and the last and the slowest frame time in milliseconds at the right edge, all on one baseline,
- the frame-time graph, as at the Standard level,
- the Load, Memory, Prep / busy and Waits / uploads rows,
- the Render row,
- the Scaling row and the Anti-aliasing row,
- the Upscaler row, only while an upscaler runs,
- the Frame limit row and the V-sync row,
- after a gap of 6 pixels (`kPerfSectionGapPx`), a dim footer line, "NXAevora Engine" with the commit of the build in brackets, drawn at 0.6 of the overlay's alpha.

The Render row shows the size that the game renders at and the size that the upscaler makes. When an upscaler runs at a quality other than Native and the two sizes differ, the row reads the source size, an arrow and the upscaled size, as `1280x720 -> 1920x1080`. Otherwise it reads the output size alone, as `1920 x 1080`.

The Upscaler row reads the upscaler's name and the quality, joined by a middle dot, as `FSR · Balanced`. The name is DLSS, FSR, XeSS or Spatial. The quality is the one that the upscaler was set up with, so it reads Native when the render resolution cannot take the chosen scale.

The overlay shows the upscaler, the quality and the sizes that run. The upscaler, the quality and the render resolution apply at the next start (section 4, the Graphics page), so until the game restarts after a change, the overlay keeps showing the running values.

### About page

The About page is the last page of the rail (item 11 of the list above). It has a header, two cards, a card of third-party notices and two buttons. Its content comes from these sources:
- The header shows the logo, the program's name and three chips. The logo is the program's window icon, and the engine uploads it once as a texture (`engine/src/nx/gpu/vk/imgui.c`). The chips show the branch and the commit, the compiler, and the operating system with the architecture. They come from the build line of `snx_build_info` (`engine/src/common/utilities/build_info.c`).
- The Game card shows the title, the version and the title ID of the game that runs. They come from `EngineMenuGameCardLoad` (`engine/src/nx/gpu/vk/engine_menu_game.h`).
- The License card shows a fixed text. It says that the project is GPL-3.0-or-later, that it is an unofficial project which is not affiliated with the makers of the game, and that the player needs their own copy of the game. The text is in `engine/src/nx/gpu/vk/engine_menu_about.cpp`.
- The card of third-party notices lists the name and the license of each component. It starts closed, and it closes again when the engine menu's context is made again. The list is a constant table in `engine_menu_about.cpp`. The page does not read `docs/CREDITS.md` or `engine/docs/CREDITS.md`.
- Copy build info copies the build line, the title, the version and the title ID to the clipboard. Open log folder opens the folder of the program's log file. The button is off while that file does not exist (`imgui_about_log_path` in `engine/src/nx/gpu/vk/imgui.c`).

## 5. Theme

The theme uses one seed color, `0xF97316`. The theme has only the dark scheme. The palette comes from an HCT port of material-color-utilities (Apache 2.0, commit `0f07b687`).

The fonts. The engine menu and the crash page take each font from its file in the `fonts/` folder of the game's data folder, when that file is there:
- **Roboto** (`fonts/Roboto-Variable.ttf`) for Latin text,
- **Noto Sans JP** (`fonts/NotoSansJP-Regular.otf`) for Japanese text, merged into the same font,
- **Material Symbols Rounded** (`fonts/MaterialSymbolsRounded-Subset.ttf`) for the icons, merged into the same font.

When a file is not there, the program uses a copy that is compiled into it. Roboto and the Material Symbols subset are made from `assets/fonts` when CMake configures the build (`engine/cmake/menu_fonts.cmake`). The Japanese copy is the Noto Sans JP subset that the console's shared fonts use (`engine/cmake/shared_fonts.cmake`, [SHARED_FONTS.md](../../../engine/docs/SHARED_FONTS.md)). It covers JIS X 0208, ASCII and Latin-1, so the full `NotoSansJP-Regular.otf` is used only when it is in `fonts/`. A recompile copies no font. When neither the file nor the copy is there, ImGui's built-in font is used.

The type scale:

| Role | Size |
|---|---|
| Title large | `kTitleLargePx` = 22 |
| Title medium | `kTitleMediumPx` = 16 |
| Body large | `kBodyLargePx` = 16 |
| Body medium | `kBodyMediumPx` = 14 |
| Label large | `kLabelLargePx` = 14 |

The UI scale is `1.25 x max(display scale, window pixel height / 1080)`. The constants are `kUiSizeFactor` = 1.25, `kReferenceHeightPx` = 1080, `kMinUiScale` = 1.25 and `kMaxUiScale` = 3.75. The scale is clamped to 1.25 to 3.75 and read each frame. A display scale that is not positive counts as 1.0. The menu is never smaller than its 1080p size.

The shape corners:

| Corner | Size |
|---|---|
| Small | `kCornerSmallPx` = 8 |
| Medium | `kCornerMediumPx` = 12 |
| Large | `kCornerLargePx` = 16 |

A pill uses half of its height.

## 6. Components

These sizes set the components. Each state layer uses `kStateHover` = 0.08, `kStateFocus` = 0.10 or `kStatePress` = 0.10, as its name says.

| Widget | Size | States |
|---|---|---|
| Switch | `kSwitchWidthPx` = 44 by `kSwitchHeightPx` = 26. Handle `kSwitchHandlePx` = 20 when on and `kSwitchHandleUnselectedPx` = 16 when off. Margin `kSwitchHandleMarginPx` = 3. Pill rounding | Off and on. The track and the handle grow between the two. Hover, focus and press layers |
| Button | Height `kButtonHeightPx` = 36. Minimum width `kButtonMinWidthPx` = 64. Horizontal padding `kButtonPaddingPx` = 20 each side. Pill rounding | Filled, tonal, outlined, text and error outlined. Hover, focus and press layers. A 1 px outline for the outlined kinds |
| Icon button | `kButtonHeightPx` = 36 square. Icon `kIconSizePx` = 20. Round | Hover, focus and press layers |
| Rail item | Height `kRailItemHeightPx` = 52. Indicator `kRailIndicatorWidthPx` = 48 by `kRailIndicatorHeightPx` = 28, at `kRailIndicatorTopPx` = 4. Label `kRailLabelPx` = 12 at `kRailLabelGapPx` = 2 below the indicator | Selected indicator (secondary container). Unselected hover, focus and press layers |
| List row | Minimum height `kRowHeightPx` = 48, or `kRowHeightTwoLinePx` = 64 with a supporting text. The row grows to fit its wrapped text. Horizontal padding `kRowPaddingPx` = 16. Icon gap `kRowIconGapPx` = 6. Two-line gap `kTwoLineGapPx` = 2. Text gap `kRowTextGapPx` = 16 | A hover layer of the on-surface color at 0.04. An optional restart mark of `kSmallIconSizePx` = 16 |
| Card | Padding `kCardPaddingPx` = 16 on all four sides. Medium corner. Height follows its content | No state. The background is `surface_container_low` |
| Dialog | Centered. Large corner. Window padding 24 horizontal by 20 vertical. Modal with a scrim | Open and close fade. A close input starts the fade |
| Exposed dropdown | Height `kDropdownHeightPx` = 44. Corner `kDropdownCornerPx` = 4. Padding `kDropdownPaddingPx` = 12. Icon `kDropdownIconPx` = 20. Indicator `kDropdownIndicatorPx` = 1, or `kDropdownIndicatorActivePx` = 2 when active. Menu corner `kMenuCornerPx` = 4, item height `kMenuItemHeightPx` = 40, item padding `kMenuItemPaddingPx` = 12, vertical padding `kMenuVerticalPaddingPx` = 8, edge margin `kMenuEdgeMarginPx` = 8 | Closed, open and closing. Hover and focus. The selected item has a secondary container background |
| Slider | Item height `kSliderItemHeightPx` = 32. Track `kSliderTrackPx` = 4. Handle radius `kSliderHandleRadiusPx` = 8. State radius `kSliderStateRadiusPx` = 16. Value label height `kSliderValueHeightPx` = 24, padding `kSliderValuePaddingPx` = 10, gap `kSliderValueGapPx` = 2, text gap `kSliderTextGapPx` = 8 | Hover, focus and press layers. A value label on drag and on a key change |
| Number field | Height `kDropdownHeightPx` = 44, the same as the exposed dropdown. Corner `kDropdownCornerPx` = 4. Padding `kDropdownPaddingPx` = 12. Outline `kTextFieldOutlinePx` = 1. Caret `kTextFieldCaretPx` = 1. Background `surface_container_highest`. Text at the body large size | Hover, focus and press layers. The outline is the outline color, or the error color after a rejected commit. A caret while an edit is open. The edit rules are in [Display, Visuals, Graphics and Performance pages](#display-visuals-graphics-and-performance-pages) |

The focus ring is `kFocusRingPx` = 2 thick and uses the secondary color. It shows only when the ImGui nav cursor is visible. A mouse click hides the nav cursor, so no focus ring follows the mouse.

Disabled text uses the MD3 disabled alpha, 0.38 (`kDisabledAlpha` in `engine/src/nx/gpu/vk/md3/md3_theme.h`). The theme sets ImGui's `style.DisabledAlpha` to it, and a disabled dropdown item draws its text at it.

Cards and rows follow one padding rule. A card has `kCardPaddingPx` (16) on all four sides. A row inside a card drops its own horizontal padding, so each item of the card starts at the card padding. A row outside a card has `kRowPaddingPx` (16) horizontal padding.

The text of a list row wraps before its right part. The text column is the row width less the horizontal padding on each side, the icon slot, the right part and the text gap. Every list row reserves the icon slot, which holds the restart mark and its gap, so the labels of the rows start at the same x. The row height is the largest of the minimum height, the height of the right part, and the wrapped text with `kRowPaddingPx` above and below it.

## 7. Motion

The curves are CSS cubic-bezier control pairs:

| Token | Control points |
|---|---|
| Standard | `kCurveStandard` = (0.2, 0.0, 0.0, 1.0) |
| Emphasized decelerate | `kCurveEmphasizedDecelerate` = (0.05, 0.7, 0.1, 1.0) |
| Emphasized accelerate | `kCurveEmphasizedAccelerate` = (0.3, 0.0, 0.8, 0.15) |

The durations are `kDurationShortMs` = 100, `kDurationShortLongMs` = 200, `kDurationMediumMs` = 300 and `kDurationMediumLongMs` = 400. The 400 ms token has no use in the mockup.

| Use | Curve | Duration (ms) |
|---|---|---|
| Panel open | Emphasized decelerate | 300 |
| Panel close | Emphasized accelerate | 200 |
| Page change (fade and offset) | Emphasized decelerate | 300 |
| Rail indicator | Standard | 200 |
| Switch | Standard | 200 |
| State layers (hover, focus, press) | Standard | 100 |
| Dropdown open | Emphasized decelerate | 300 |
| Dropdown close | Standard | 100 |
| Slider value label | Standard | 100 |
| Dialog and scrim open | Emphasized decelerate | 300 |
| Dialog and scrim close | Emphasized accelerate | 200 |
| Bottom bar hint crossfade | Standard | 100 |
| Page scroll | Standard | 200 |

The "Reduce motion" setting on the Display page makes every transition instant. A tween returns its target at once when reduce motion is on.

## 8. Fades

The panel fades as one picture. The menu draws the panel opaque into an offscreen target, then composites the target with the panel alpha. The mockup uses an SDL target texture. The engine needs the same offscreen layer in its Vulkan overlay path.

All draw-list colors follow `style.Alpha`. A page fade and a component fade use `ImGui::PushStyleVar(ImGuiStyleVar_Alpha, value)`, so every color of the page or the component follows the value. The text, the icons and the focus ring use `ImGui::GetColorU32(color, alpha_mul)` for the same result.

## 9. Dropdown placement

The dropdown menu has the left edge and the width of the field. It opens below the field. When the space below is too small, it opens above the field. When neither side has the full height, it opens on the larger side with a limited height, and it scrolls to show the selected item. The menu never covers the field, and it grows away from the field. It keeps `kMenuEdgeMarginPx` (8) from the edge of the visible page area.

## 10. Scrolling

The mouse wheel and the navigation scroll are eased. The wheel step adds to the target and not to the eased value, so quick notches keep the full distance. A scrollbar drag is direct and cancels the eased motion. Reduce motion makes the scroll direct. The scroll tween uses the standard curve and 200 ms.

The nav scroll keeps the focused row of a page visible. The whole row box counts, not only the right part. A row above the view scrolls to its top, and a row below the view scrolls to its bottom. The first nav row of a page scrolls to 0, and the last nav row scrolls to the maximum. A nav row is a row with a right part that is not disabled. The maximum uses the content of this frame, including the growth of the page card in this frame, and not the value that ImGui wrote in the last frame.

The rail scrolls to the selected page in the same way. The rail has no visible scrollbar. It scrolls only when its items are taller than its body, and it keeps the selected item fully visible after each page change. The first item scrolls the rail to 0, and the last item scrolls it to the maximum.

## 11. ImGui 1.93.0 notes

The mockup depends on these ImGui rules. A note gives the flag or the function name.

- `ImGui::PushFont(nullptr, size)` pushes an unscaled pixel size. The style fields `FontSizeBase`, `FontScaleMain` and `FontScaleDpi` scale it. `ImGui::StyleColorsDark` is the base, and `ScaleAllSizes` scales the sizes.
- A custom widget is one ImGui item. `ImGui::ItemSize`, `ImGui::ItemAdd` and `ImGui::ButtonBehavior` give it an id, so keyboard and gamepad navigation reach it.
- The focus ring reads `ImGuiContext::NavCursorVisible` with `ImGui::IsItemFocused`. A mouse click clears the nav cursor.
- `ImGuiChildFlags_NavFlattened` on the top bar, the bottom bar, the rail, the page and each card lets the navigation cross the child windows.
- `ImGuiChildFlags_AlwaysUseWindowPadding` on a borderless child keeps the pushed `WindowPadding`. Without it the child ignores the padding.
- `ImGuiChildFlags_AutoResizeY` lets a card take the height of its content.
- `ImGui::SetNextWindowPos(pos, ImGuiCond_Always)` on a popup skips `FindBestWindowPosForPopup` and `ClampWindowPos`. `ImGui::SetNextWindowSize(size, ImGuiCond_Always)` replaces the forced `AlwaysAutoResize`. `ImGui::BeginPopup` then uses the position and the size as given.
- The dropdown popup has a transparent `ImGuiCol_PopupBg` and draws its own background. `ImGuiStyleVar_PopupRounding` and `PopupBorderSize` set its shape.
- A closing fade uses `ImGuiWindowFlags_NoInputs`.
- The eased page scroll reads `window->ScrollTarget` and `window->ScrollTargetCenterRatio` after `ImGui::NewFrame` wrote the wheel and the nav scroll. `ImGui::GetIO().MouseWheel` gives the wheel step. `ImGui::SetScrollY(window, value)` writes the eased value. A scrollbar drag sets `window->Scroll` directly and shows as `context->ActiveId == ImGui::GetWindowScrollbarID(window, ImGuiAxis_Y)`.
- The rail items take no nav focus: each one is drawn with `ImGuiItemFlags_NoNav` (`ImGui::PushItemFlag`). A page change moves the focus to the page's first enabled item with `ImGui::SetNavID` and `ImGui::NavMoveRequestCancel`. When a field is being edited, the rail sets the nav ID to 0 and clears the active item with `ImGui::ClearActiveID`, so the field commits.
- The slider reads `ImGuiKey_GamepadDpadLeft` and `ImGuiKey_GamepadDpadRight` (or the arrow keys) with `IsKeyPressed(key, true)`, then calls `ImGui::NavMoveRequestCancel` so the key does not also move the nav.
- A dialog uses `ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f))` and `ImGui::BeginPopupModal` with `AlwaysAutoResize`, `NoTitleBar`, `NoSavedSettings` and `NoMove`. The scrim color `ImGuiCol_ModalWindowDimBg` is read before `Begin` and pushed with a scaled alpha. `ImGuiStyleVar_Alpha` fades the content. At zero alpha `ImGui::CloseCurrentPopup` closes the modal.
- `ImGuiConfigFlags_NavEnableKeyboard` and `ImGuiConfigFlags_NavEnableGamepad` turn on the navigation. `ImGuiWindowFlags_NoBringToFrontOnFocus` keeps the panel in order.
- `ImGui::IsWindowAppearing` marks the first frame of a limited dropdown, so the menu can scroll to the selected item before it is drawn.

## 12. Overlaps with the ScarletNX SDL overlay

These parts of the old overlay share data or input with the engine menu. Check each one before a delete. The names are file and function names.

- The keyboard box: `overlay_keyboard_*` in `overlay.c`. The software keyboard dialog reads its request, and the box's own taps and gamepad buttons stay idle while the windows run.
- `gamepad_map` and the `gamepad_pN_*` keys: the Controllers page changes them, and the `.ini` file keeps them (`gamepad.c`, `imgui_settings.c`, `sdl3.c`, `engine_menu_input.cpp`, `settings.txt`).
- `stats` and `showcase`: the F12 and F6 hotkeys in `sdl3.c` and the rows of the Debug page set them.
- The input gate `owned`: `imgui_sdl_event` in `imgui_sdl.c` and `imgui_sdl.h`.
- The `imgui` setting in `settings.txt`: `imgui=0` switches the debug windows off. The engine menu and its software keyboard still draw.

The per-player gamepad settings are on the Controllers page, in section 4.

## 13. Migration

The base and the move of the functions are units 4 to 6 of phase 7.5 in `ROADMAP.md`.

1. Unit 4, the base in the engine: the theme, the fonts, the widgets, the shell and the host tests.
2. Unit 5, the move of the functions: one screen or one group per pull request. The old screen is deleted in the same pull request. The game never switches between the old and the new UI.
3. Unit 6, the removal of the rest of the old UI, and the finish of the docs.

Each move deleted its old screen in the same pull request, so the game never had two screens for one function. The first move moved the Display and Performance pages, the second the Graphics page, the third the Mouse, Keyboard and Controllers pages, and the fourth the Debug page. The old ImGui menu bar is gone too, and About is a page of the engine menu.

The On-screen controls page is group 6 of unit 5. The software keyboard dialog is group 7 of unit 5, and it is done. The per-player gamepad pages (issue #195) are group 8 of unit 5. Their functions are on the Controllers page, in section 4.

The third-party parts go into `docs/CREDITS.md` in unit 4. These parts are the HCT port and the fonts.
