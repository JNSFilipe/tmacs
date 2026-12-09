/* Define frame-object for GNU Emacs.
   Copyright (C) 1993-1994, 1999-2026 Free Software Foundation, Inc.

This file is part of GNU Emacs.

GNU Emacs is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or (at
your option) any later version.

GNU Emacs is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with GNU Emacs.  If not, see <https://www.gnu.org/licenses/>.  */

#ifndef EMACS_FRAME_H
#define EMACS_FRAME_H

#include "termhooks.h"
#include "window.h"

INLINE_HEADER_BEGIN

enum vertical_scroll_bar_type
{
  vertical_scroll_bar_none,
  vertical_scroll_bar_left,
  vertical_scroll_bar_right
};

enum internal_border_part
  {
   INTERNAL_BORDER_NONE,
   INTERNAL_BORDER_LEFT_EDGE,
   INTERNAL_BORDER_TOP_LEFT_CORNER,
   INTERNAL_BORDER_TOP_EDGE,
   INTERNAL_BORDER_TOP_RIGHT_CORNER,
   INTERNAL_BORDER_RIGHT_EDGE,
   INTERNAL_BORDER_BOTTOM_RIGHT_CORNER,
   INTERNAL_BORDER_BOTTOM_EDGE,
   INTERNAL_BORDER_BOTTOM_LEFT_CORNER,
  };

/* The structure representing a frame.  */

struct frame
{
  union vectorlike_header header;

  /* All Lisp_Object components must come first.
     That ensures they are all aligned normally.  */

  /* Name of this frame: a Lisp string.  It is used for looking up resources,
     as well as for the title in some cases.  */
  Lisp_Object name;

  /* This is the frame title specified explicitly, if any.
     Usually it is nil.  */
  Lisp_Object title;

  /* This frame's parent frame, if it has one.  */
  Lisp_Object parent_frame;

  /* Last device to move over this frame.  Any value that isn't a
     string means the "Virtual core pointer".  */
  Lisp_Object last_mouse_device;

  /* The frame which should receive keystrokes that occur in this
     frame, or nil if they should go to the frame itself.  This is
     usually nil, but if the frame is minibufferless, we can use this
     to redirect keystrokes to a surrogate minibuffer frame when
     needed.

     Note that a value of nil is different from having the field point
     to the frame itself.  Whenever the Fselect_frame function is used
     to shift from one frame to the other, any redirections to the
     original frame are shifted to the newly selected frame; if
     focus_frame is nil, Fselect_frame will leave it alone.  */
  Lisp_Object focus_frame;

  /* This frame's root window.  Every frame has one.
     If the frame has only a minibuffer window, this is it.
     Otherwise, if the frame has a minibuffer window, this is its sibling.  */
  Lisp_Object root_window;

  /* This frame's selected window.
     Each frame has its own window hierarchy
     and one of the windows in it is selected within the frame.
     This window may be the mini-window of the frame, if any.
     The selected window of the selected frame is Emacs's selected window.  */
  Lisp_Object selected_window;

  /* This frame's selected window when run_window_change_functions was
     called the last time on this frame.  */
  Lisp_Object old_selected_window;

  /* This frame's minibuffer window.
     Most frames have their own minibuffer windows,
     but only the selected frame's minibuffer window
     can actually appear to exist.  */
  Lisp_Object minibuffer_window;

  /* Parameter alist of this frame.
     These are the parameters specified when creating the frame
     or modified with modify-frame-parameters.  */
  Lisp_Object param_alist;

  /* Vector describing the items to display in the menu bar.
     Each item has four elements in this vector.
     They are KEY, STRING, SUBMAP, and HPOS.
     (HPOS is not used in when the X toolkit is in use.)
     There are four additional elements of nil at the end, to terminate.  */
  Lisp_Object menu_bar_items;

  /* Hash table of FACE-NAME keys and FACE-VECTOR-DATA values.  */
  Lisp_Object face_hash_table;

  /* Predicate for selecting buffers for other-buffer.  */
  Lisp_Object buffer_predicate;

  /* List of buffers viewed in this frame, for other-buffer.  */
  Lisp_Object buffer_list;

  /* List of buffers that were viewed, then buried in this frame.  The
     most recently buried buffer is first.  For last-buffer.  */
  Lisp_Object buried_buffer_list;

  /* Desired and current tab-bar items.  */
  Lisp_Object tab_bar_items;
  /* tab_bar_items should be the last Lisp_Object member.  */

  /* Cache of realized faces.  */
  struct face_cache *face_cache;

  /* Cache of realized images, which may be shared with other
     frames.  */
  struct image_cache *image_cache;

  /* Unique frame id.  */
  EMACS_UINT id;

  /* Glyph pool and matrix.  */
  struct glyph_pool *current_pool;
  struct glyph_pool *desired_pool;
  struct glyph_matrix *desired_matrix;
  struct glyph_matrix *current_matrix;

  /* Bitfield area begins here.  Keep them together to avoid extra padding.  */

  /* True means that glyphs on this frame have been initialized so it can
     be used for output.  */
  bool_bf glyphs_initialized_p : 1;

  /* Set to true in adjust_frame_size when one of the frame's sizes
     changed.  Clear the frame in clear_garbaged_frames if set.  */
  bool_bf resized_p : 1;

  /* Set to true if the default face for the frame has been
     realized.  Reset to zero whenever the default face changes.
     Used to see the difference between a font change and face change.  */
  bool_bf default_face_done_p : 1;

  /* Set to true if this frame has already been hscrolled during
     current redisplay.  */
  bool_bf already_hscrolled_p : 1;

  /* Set to true when current redisplay has updated frame.  */
  bool_bf updated_p : 1;

  /* True means that fonts have been loaded since the last glyph
     matrix adjustments.  */
  bool_bf fonts_changed : 1;

  /* True means that cursor type has been changed.  */
  bool_bf cursor_type_changed : 1;

  /* True if it needs to be redisplayed.  */
  bool_bf redisplay : 1;

  /* Next two bitfields are mutually exclusive.  They might both be
     zero if the frame has been made invisible without an icon.  */

  /* Nonzero if the frame is currently displayed; we check
     it to see if we should bother updating the frame's contents. */
  unsigned visible : 1;

  /* True if the frame is currently iconified.  Do not
     set this directly, use SET_FRAME_ICONIFIED instead.  */
  bool_bf iconified : 1;

  /* True if this frame should be fully redisplayed.  Disables all
     optimizations while rebuilding matrices and redrawing.  */
  bool_bf garbaged : 1;

  /* False means, if this frame has just one window,
     show no modeline for that window.  */
  bool_bf wants_modeline : 1;

  /* True means raise this frame to the top of the heap when selected.  */
  bool_bf auto_raise : 1;

  /* True means lower this frame to the bottom of the stack when left.  */
  bool_bf auto_lower : 1;

  /* True if frame's root window can't be split.  */
  bool_bf no_split : 1;

  /* If this is set, then Emacs won't change the frame name to indicate
     the current buffer, etcetera.  If the user explicitly sets the frame
     name, this gets set.  If the user sets the name to Qnil, this is
     cleared.  */
  bool_bf explicit_name : 1;

  /* True if at least one window on this frame changed since the last
     call of run_window_change_functions.  Changes are either "state
     changes" (a window has been created, deleted or got assigned
     another buffer) or "size changes" (the total or body size of a
     window changed).  run_window_change_functions exits early unless
     either this flag is true or a window selection happened on this
     frame.  */
  bool_bf window_change : 1;

  /* True if running window state change functions has been explicitly
     requested for this frame since last redisplay.  */
  bool_bf window_state_change : 1;

  /* True if the mouse has moved on this display device
     since the last time we checked.  */
  bool_bf mouse_moved : 1;

  /* True means that all windows except mini-window and
     selected window on this frame have frozen window starts.  */
  bool_bf frozen_window_starts : 1;

  /* The output method says how the contents of this frame are
     displayed.  It could be using termcap, or using an X window.
     This must be the same as the terminal->type. */
  ENUM_BF (output_method) output_method : 4;

  /* True if this is an undecorated frame.  */
  bool_bf undecorated : 1;

  /* Non-zero if display of truncation and continuation glyphs outside
     the fringes is suppressed.  */
  bool_bf no_special_glyphs : 1;

  /* True means set_window_size_hook requests can be processed for
     this frame.  */
  bool_bf can_set_window_size : 1;

  /* Set to true after this frame was made by `make-frame'.  */
  bool_bf after_make_frame : 1;

  /* Non-zero if this frame's faces need to be recomputed.  */
  bool_bf face_change : 1;

  /* Non-zero if this frame's image cache and face cache cannot be
     freed because the frame is in the process of being redisplayed.  */
  bool_bf inhibit_clear_image_cache : 1;

  /* True when new_width or new_height were set by change_frame_size,
     false when they were set by adjust_frame_size internally or not
     set.  */
  bool_bf new_size_p : 1;

  /* True when the frame isn't selected, and selecting it in the
     future should select the mini-window rather than the currently
     selected window in the frame, assuming there is still an active
     minibuffer in that mini-window.  */
  bool_bf select_mini_window_flag : 1;
  /* Bitfield area ends here.  */

  /* This frame's change stamp, set the last time window change
     functions were run for this frame.  Should never be 0 because
     that's the change stamp of a new window.  A window was not on a
     frame the last run_window_change_functions was called on it if
     it's change stamp differs from that of its frame.  */
  int change_stamp;

  /* This frame's number of windows, set the last time window change
     functions were run for this frame.  Should never be 0 even for
     minibuffer-only frames.  If no window has been added, this allows
     to detect whether a window was deleted on this frame since the
     last time run_window_change_functions was called on it.  */
  ptrdiff_t number_of_windows;

  /* Number of frame lines (rounded up) of tab bar.  */
  int tab_bar_lines;

  /* Height of frame internal tab bar in pixels.  */
  int tab_bar_height;

  int n_tab_bar_rows;
  int n_tab_bar_items;

  /* A buffer for decode_mode_line.  */
  char *decode_mode_spec_buffer;

  /* See do_line_insertion_deletion_costs for info on these arrays.  */
  /* Cost of inserting 1 line on this frame.  */
  int *insert_line_cost;
  /* Cost of deleting 1 line on this frame.  */
  int *delete_line_cost;
  /* Cost of inserting n lines on this frame.  */
  int *insert_n_lines_cost;
  /* Cost of deleting n lines on this frame.  */
  int *delete_n_lines_cost;

  /* Text width and height of this frame in (and maybe rounded to) frame
     columns and lines.  */
  int text_cols, text_lines;
  /* Text width and height of this frame in pixels.  */
  int text_width, text_height;

  /* Native width of this frame in (and maybe rounded to) frame columns
     and lines.  */
  int total_cols, total_lines;
  /* Native width and height of this frame in pixels.  */
  int pixel_width, pixel_height;
  /* New native width and height of this frame for pending size change,
     in pixels.  -1 if no change pending.  */
  int new_width, new_height;

  /* Pixel position of the frame window (x and y offsets in root window).  */
  int left_pos, top_pos;

  /* Number of lines of menu bar.  */
  int menu_bar_lines;

  /* Pixel height of menubar.  */
  int menu_bar_height;

  /* Canonical X unit.  Width of default font, in pixels.  */
  int column_width;

  /* Canonical Y unit.  Height of a line, in pixels.  */
  int line_height;

  /* The terminal device that this frame uses.  If this is NULL, then
     the frame has been deleted.  */
  struct terminal *terminal;

  /* Device-dependent, frame-local auxiliary data used for displaying
     the contents.  When the frame is deleted, this data is deleted as
     well.  */
  union output_data
  {
    struct tty_output *tty;		/* From termchar.h.  */
  }
  output_data;


  /* The baud rate that was used to calculate costs for this frame.  */
  intmax_t cost_calculation_baud_rate;

  /* All display backends seem to need these two pixel values.  */
  unsigned long background_pixel;
  unsigned long foreground_pixel;

  /* Z-order of child frames.  */
  int z_order;
} GCALIGNED_STRUCT;

/* Most code should use these functions to set Lisp fields in struct frame.  */

INLINE void
fset_buffer_list (struct frame *f, Lisp_Object val)
{
  f->buffer_list = val;
}
INLINE void
fset_buried_buffer_list (struct frame *f, Lisp_Object val)
{
  f->buried_buffer_list = val;
}
INLINE void
fset_face_hash_table (struct frame *f, Lisp_Object val)
{
  f->face_hash_table = val;
}
INLINE void
fset_focus_frame (struct frame *f, Lisp_Object val)
{
  f->focus_frame = val;
}
INLINE void
fset_menu_bar_items (struct frame *f, Lisp_Object val)
{
  f->menu_bar_items = val;
}
INLINE void
fset_name (struct frame *f, Lisp_Object val)
{
  f->name = val;
}
INLINE void
fset_param_alist (struct frame *f, Lisp_Object val)
{
  f->param_alist = val;
}
INLINE void
fset_root_window (struct frame *f, Lisp_Object val)
{
  f->root_window = val;
}
INLINE void
fset_selected_window (struct frame *f, Lisp_Object val)
{
  f->selected_window = val;
}
INLINE void
fset_old_selected_window (struct frame *f, Lisp_Object val)
{
  f->old_selected_window = val;
}
INLINE void
fset_title (struct frame *f, Lisp_Object val)
{
  f->title = val;
}
INLINE void
fset_tab_bar_items (struct frame *f, Lisp_Object val)
{
  f->tab_bar_items = val;
}
INLINE double
NUMVAL (Lisp_Object x)
{
  return NUMBERP (x) ? XFLOATINT (x) : -1;
}

INLINE double
default_pixels_per_inch_x (void)
{
  Lisp_Object v = (CONSP (Vdisplay_pixels_per_inch)
		   ? XCAR (Vdisplay_pixels_per_inch)
		   : Vdisplay_pixels_per_inch);
  return NUMVAL (v) > 0 ? NUMVAL (v) : 72.0;
}

INLINE double
default_pixels_per_inch_y (void)
{
  Lisp_Object v = (CONSP (Vdisplay_pixels_per_inch)
		   ? XCDR (Vdisplay_pixels_per_inch)
		   : Vdisplay_pixels_per_inch);
  return NUMVAL (v) > 0 ? NUMVAL (v) : 72.0;
}

#define FRAME_KBOARD(f) ((f)->terminal->kboard)

/* Return a pointer to the image cache of frame F.  */
#define FRAME_IMAGE_CACHE(F) ((F)->image_cache)

#define XFRAME(p) \
  (eassert (FRAMEP (p)), XUNTAG (p, Lisp_Vectorlike, struct frame))
#define XSETFRAME(a, b) XSETPSEUDOVECTOR (a, b, PVEC_FRAME)

/* Given a window, return its frame as a Lisp_Object.  */
#define WINDOW_FRAME(w) ((w)->frame)

/* Test a frame for particular kinds of display methods.  */
#define FRAME_INITIAL_P(f) ((f)->output_method == output_initial)
#define FRAME_TERMCAP_P(f) ((f)->output_method == output_termcap)

/* Dots per inch of the screen the frame F is on.  */

/* Defaults when no window system available.  */

#define FRAME_RES_X(f)	default_pixels_per_inch_x ()
#define FRAME_RES_Y(f)	default_pixels_per_inch_y ()
#define FRAME_RES(f)	default_pixels_per_inch_y ()

/* Return a pointer to the structure holding information about the
   region of text, if any, that is currently shown in mouse-face on
   frame F.  We need to define two versions because a TTY-only build
   does not have FRAME_DISPLAY_INFO.  */
# define MOUSE_HL_INFO(F)					\
  (&(F)->output_data.tty->display_info->mouse_highlight)

/* True if frame F is still alive (not deleted).  */
#define FRAME_LIVE_P(f) ((f)->terminal != 0)

/* True if frame F is a minibuffer-only frame.  */
#define FRAME_MINIBUF_ONLY_P(f) \
  EQ (FRAME_ROOT_WINDOW (f), FRAME_MINIBUF_WINDOW (f))

/* True if frame F contains it's own minibuffer window.  Frame always has
   minibuffer window, but it could use minibuffer window of another frame.  */
#define FRAME_HAS_MINIBUF_P(f)					\
  (WINDOWP (f->minibuffer_window)				\
   && XFRAME (XWINDOW (f->minibuffer_window)->frame) == f)

/* Scale factor of frame F.  */
# define FRAME_SCALE_FACTOR(f) 1

/* Native width and height of frame F, in pixels and frame
   columns/lines.  */
#define FRAME_PIXEL_WIDTH(f) ((f)->pixel_width)
#define FRAME_PIXEL_HEIGHT(f) ((f)->pixel_height)
#define FRAME_TOTAL_COLS(f) ((f)->total_cols)
#define FRAME_TOTAL_LINES(f) ((f)->total_lines)

/* Text width and height of frame F, in pixels and frame
   columns/lines.  */
#define FRAME_TEXT_WIDTH(f) (f)->text_width
#define FRAME_TEXT_HEIGHT(f) (f)->text_height
#define FRAME_COLS(f) ((f)->text_cols)
#define FRAME_LINES(f) ((f)->text_lines)

/* Size of frame F's internal menu bar in frame lines and pixels.  */
#define FRAME_MENU_BAR_LINES(f) (f)->menu_bar_lines
#define FRAME_MENU_BAR_HEIGHT(f) (f)->menu_bar_height

/* Size of frame F's tab bar in frame lines and pixels.  */
#define FRAME_TAB_BAR_LINES(f) (f)->tab_bar_lines
#define FRAME_TAB_BAR_HEIGHT(f) (f)->tab_bar_height

/* Height of frame F's top margin in frame lines.  */
#define FRAME_TOP_MARGIN(F)			\
  (FRAME_MENU_BAR_LINES (F) + FRAME_TAB_BAR_LINES (F))

/* Pixel height of frame F's top margin.  */

#define FRAME_TOP_MARGIN_HEIGHT(F)		\
  (FRAME_MENU_BAR_HEIGHT (F) + FRAME_TAB_BAR_HEIGHT (F))

/* Size of both vertical margins combined.  */

#define FRAME_MARGINS(F) FRAME_TOP_MARGIN (F)

#define FRAME_MARGIN_HEIGHT(F) FRAME_TOP_MARGIN_HEIGHT (F)

/* True if frame F is currently visible.  */
#define FRAME_VISIBLE_P(f) (f)->visible

/* True if frame F is currently iconified.  */
#define FRAME_ICONIFIED_P(f) (f)->iconified

/* Mark frame F as currently garbaged.  */
#define SET_FRAME_GARBAGED(f)				\
  (frame_garbaged = true, fset_redisplay (f), f->garbaged = true)

/* True if frame F is currently garbaged.  */
#define FRAME_GARBAGED_P(f) (f)->garbaged

/* True means do not allow splitting this frame's window.  */
#define FRAME_NO_SPLIT_P(f) (f)->no_split

/* Not really implemented.  */
#define FRAME_WANTS_MODELINE_P(f) (f)->wants_modeline

/* True if all windows except selected window and mini window
   are frozen on frame F.  */
#define FRAME_WINDOWS_FROZEN(f) (f)->frozen_window_starts

/* True if at least one window changed on frame F since the last time
   window change functions were run on F.  */
#define FRAME_WINDOW_CHANGE(f) (f)->window_change

/* True if running window state change functions has been explicitly
   requested for this frame since last redisplay.  */
#define FRAME_WINDOW_STATE_CHANGE(f) (f)->window_state_change

/* The minibuffer window of frame F, if it has one; otherwise nil.  */
#define FRAME_MINIBUF_WINDOW(f) f->minibuffer_window

/* The root window of the window tree of frame F.  */
#define FRAME_ROOT_WINDOW(f) f->root_window

/* The currently selected window of frame F.  */
#define FRAME_SELECTED_WINDOW(f) f->selected_window
/* The old selected window of frame F.  */
#define FRAME_OLD_SELECTED_WINDOW(f) f->old_selected_window

#define FRAME_INSERT_COST(f) (f)->insert_line_cost
#define FRAME_DELETE_COST(f) (f)->delete_line_cost
#define FRAME_INSERTN_COST(f) (f)->insert_n_lines_cost
#define FRAME_DELETEN_COST(f) (f)->delete_n_lines_cost
#define FRAME_FOCUS_FRAME(f) f->focus_frame

INLINE struct frame *
FRAME_PARENT_FRAME (struct frame *f)
{
  return NILP (f->parent_frame) ? NULL : XFRAME (f->parent_frame);
}

#define FRAME_UNDECORATED(f) ((f)->undecorated)

#define FRAME_NO_SPECIAL_GLYPHS(f) ((f)->no_special_glyphs)

/* Maximum + 1 legitimate value for FRAME_CURSOR_X.  */
#define FRAME_CURSOR_X_LIMIT(f) FRAME_COLS (f)

#define FRAME_MENU_BAR_ITEMS(f) (f->menu_bar_items)
#define FRAME_COST_BAUD_RATE(f) ((f)->cost_calculation_baud_rate)

#define FRAME_FOREGROUND_PIXEL(f) ((f)->foreground_pixel)
#define FRAME_BACKGROUND_PIXEL(f) ((f)->background_pixel)

/* Return a pointer to the face cache of frame F.  */
#define FRAME_FACE_CACHE(F)	(F)->face_cache

/* Return the size of message_buf of the frame F.  We multiply the
   width of the frame by 4 because multi-byte form may require at most
   4-byte for a character.  */

#define FRAME_MESSAGE_BUF_SIZE(f) (4 * FRAME_COLS (f))

#define CHECK_FRAME(x) \
  CHECK_TYPE (FRAMEP (x), Qframep, x)

#define CHECK_LIVE_FRAME(x) \
  CHECK_TYPE (FRAMEP (x) && FRAME_LIVE_P (XFRAME (x)), Qframe_live_p, x)

/* FOR_EACH_FRAME (LIST_VAR, FRAME_VAR) followed by a statement is a
   `for' loop which iterates over the elements of Vframe_list.  The
   loop will set FRAME_VAR, a Lisp_Object, to each frame in
   Vframe_list in succession and execute the statement.  LIST_VAR
   should be a Lisp_Object too; it is used to iterate through the
   Vframe_list.  Note that this macro walks over child frames and
   the tooltip frame as well.

   This macro is a holdover from a time when multiple frames weren't always
   supported.  An alternate definition of the macro would expand to
   something which executes the statement once.  */
#define FOR_EACH_FRAME(list_var, frame_var)	 \
  for ((list_var) = Vframe_list;		 \
       (CONSP (list_var)			 \
	&& (frame_var = XCAR (list_var), true)); \
       list_var = XCDR (list_var))

/* Reflect mouse movement when a complete frame update is performed.  */
#define FRAME_MOUSE_UPDATE(frame)				\
  do {								\
    Mouse_HLInfo *hlinfo = MOUSE_HL_INFO (frame);		\
    if (frame == hlinfo->mouse_face_mouse_frame)		\
      {								\
	block_input ();						\
	note_mouse_highlight (hlinfo->mouse_face_mouse_frame,	\
			      hlinfo->mouse_face_mouse_x,	\
			      hlinfo->mouse_face_mouse_y);	\
	unblock_input ();					\
      }								\
  } while (false)

/* Handy macro to construct an argument to Fmodify_frame_parameters.  */
#define AUTO_FRAME_ARG(name, parameter, value)		\
  AUTO_LIST1 (name, AUTO_CONS_EXPR (parameter, value))

extern EMACS_UINT frame_next_id;
extern EMACS_UINT frame_set_id (struct frame *f, EMACS_UINT id);
extern EMACS_UINT frame_set_id_from_params (struct frame *f, Lisp_Object params);

/* False means there are no visible garbaged frames.  */
extern bool frame_garbaged;

/* Set iconified status of frame F.  */
INLINE void
SET_FRAME_ICONIFIED (struct frame *f, int i)
{

  eassert (0 <= (i) && (i) <= 1);

  f->iconified = i;

}

extern Lisp_Object selected_frame;
extern Lisp_Object old_selected_frame;

extern int frame_default_tab_bar_height;

extern int frame_default_tool_bar_height;

# define WINDOW_SYSTEM_RETURN _Noreturn ATTRIBUTE_COLD

extern WINDOW_SYSTEM_RETURN struct frame *
  decode_window_system_frame (Lisp_Object);
extern struct frame *decode_live_frame (Lisp_Object);
extern struct frame *decode_any_frame (Lisp_Object);
extern struct frame *make_initial_frame (void);
extern struct frame *make_frame (bool);
extern bool frame_redisplay_p (struct frame *);
extern int tty_child_pos_param (struct frame *, Lisp_Object,
				Lisp_Object, int, int);
extern int tty_child_size_param (struct frame *, Lisp_Object,
				 Lisp_Object, int);

struct frame *make_minibuffer_frame (void);


extern WINDOW_SYSTEM_RETURN void check_window_system (struct frame *);
struct frame *decode_tty_frame (Lisp_Object frame);

extern struct frame *root_frame (struct frame *f);
extern Lisp_Object delete_frame (Lisp_Object, Lisp_Object);
extern bool frame_inhibit_resize (struct frame *, bool, Lisp_Object);
extern void adjust_frame_size (struct frame *, int, int, int, bool,
			       Lisp_Object);
extern Lisp_Object mouse_position (bool);
extern void frame_size_history_extra (struct frame *, Lisp_Object,
				      int, int, int, int, int, int);
extern Lisp_Object Vframe_list;

/* Value is a pointer to the selected frame.  If the selected frame
   isn't live, abort.  */

#define SELECTED_FRAME()				\
     ((FRAMEP (selected_frame)				\
       && FRAME_LIVE_P (XFRAME (selected_frame)))	\
      ? XFRAME (selected_frame)				\
      : (emacs_abort (), (struct frame *) 0))

/* Set visibility of frame F.
   We call redisplay_other_windows to make sure the frame gets redisplayed
   if some changes were applied to it while it wasn't visible (and hence
   wasn't redisplayed).  */
INLINE void
SET_FRAME_VISIBLE (struct frame *f, bool v)
{
  if (v)
    {
      if (v == 1 && f->visible != 1)
	redisplay_other_windows ();
      if (FRAME_GARBAGED_P (f))
	frame_garbaged = true;
    }
  /* If F is a child frame on a tty and is the selected frame, try to
     re-select the frame that was selected before F.  */
  else if (is_tty_child_frame (f) && f == XFRAME (selected_frame))
    do_switch_frame (mru_rooted_frame (f), 0, 0, Qnil);

  f->visible = v;
}

/***********************************************************************
			Display-related Macros
 ***********************************************************************/

/* Canonical y-unit on frame F.
   This value currently equals the line height of the frame (which is
   the height of the default font of F).  */
#define FRAME_LINE_HEIGHT(F) ((F)->line_height)

/* Canonical x-unit on frame F.
   This value currently equals the average width of the default font of F.  */
#define FRAME_COLUMN_WIDTH(F) ((F)->column_width)

/* Return a non-null pointer to the cached face with ID on frame F.  */

INLINE struct face *
FACE_FROM_ID (struct frame *f, int id)
{
  eassert (0 <= id && id < FRAME_FACE_CACHE (f)->used);
  return FRAME_FACE_CACHE (f)->faces_by_id[id];
}

/* Return a pointer to the face with ID on frame F, or null if such a
   face doesn't exist.  */

INLINE struct face *
FACE_FROM_ID_OR_NULL (struct frame *f, int id)
{
  int used = FRAME_FACE_CACHE (f)->used;
  eassume (0 <= used);
  return 0 <= id && id < used ? FRAME_FACE_CACHE (f)->faces_by_id[id] : NULL;
}

/* A non-null pointer to the image with id ID on frame F.  */

INLINE struct image *
IMAGE_FROM_ID (struct frame *f, int id)
{
  eassert (0 <= id && id < FRAME_IMAGE_CACHE (f)->used);
  return FRAME_IMAGE_CACHE (f)->images[id];
}

/* Value is a pointer to the image with id ID on frame F, or null if
   no image with that id exists.  */

INLINE struct image *
IMAGE_OPT_FROM_ID (struct frame *f, int id)
{
  int used = FRAME_IMAGE_CACHE (f)->used;
  eassume (0 <= used);
  return 0 <= id && id < used ? FRAME_IMAGE_CACHE (f)->images[id] : NULL;
}

/***********************************************************************
	    Conversion between canonical units and pixels
 ***********************************************************************/

/* Canonical x-values are fractions of FRAME_COLUMN_WIDTH, canonical
   y-unit are fractions of FRAME_LINE_HEIGHT of a frame.  Both are
   represented as Lisp numbers, i.e. integers or floats.  */

/* Convert canonical value X to pixels.  F is the frame whose
   canonical char width is to be used.  X must be a Lisp integer or
   float.  Value is a C integer.  */
#define FRAME_PIXEL_X_FROM_CANON_X(F, X)		\
  ((int) (XFLOATINT (X) * FRAME_COLUMN_WIDTH (F)))

/* Convert canonical value Y to pixels.  F is the frame whose
   canonical character height is to be used.  X must be a Lisp integer
   or float.  Value is a C integer.  */
#define FRAME_PIXEL_Y_FROM_CANON_Y(F, Y)		\
  ((int) (XFLOATINT (Y) * FRAME_LINE_HEIGHT (F)))

/* Convert pixel-value X to canonical units.  F is the frame whose
   canonical character width is to be used.  X is a C integer.  Result
   is a Lisp float if X is not a multiple of the canon width,
   otherwise it's a Lisp integer.  */
#define FRAME_CANON_X_FROM_PIXEL_X(F, X)			\
  ((X) % FRAME_COLUMN_WIDTH (F) != 0				\
   ? make_float ((double) (X) / FRAME_COLUMN_WIDTH (F))		\
   : make_fixnum ((X) / FRAME_COLUMN_WIDTH (F)))

/* Convert pixel-value Y to canonical units.  F is the frame whose
   canonical character height is to be used.  Y is a C integer.
   Result is a Lisp float if Y is not a multiple of the canon width,
   otherwise it's a Lisp integer.  */
#define FRAME_CANON_Y_FROM_PIXEL_Y(F, Y)			\
  ((Y) % FRAME_LINE_HEIGHT (F)					\
   ? make_float ((double) (Y) / FRAME_LINE_HEIGHT (F))		\
   : make_fixnum ((Y) / FRAME_LINE_HEIGHT (F)))



/* Manipulating pixel sizes and character sizes.  Text terminals have
   no internal borders, fringes or scroll bars, so only the top margin
   (the menu bar and tab bar) separates pixel sizes from text sizes.

   Return the upper/left pixel position of the character cell on frame F
   at ROW/COL.  */
#define FRAME_LINE_TO_PIXEL_Y(f, row) ((row) * FRAME_LINE_HEIGHT (f))

#define FRAME_COL_TO_PIXEL_X(f, col) ((col) * FRAME_COLUMN_WIDTH (f))

/* Return the pixel width/height of frame F if it has
   COLS columns/LINES rows.  */
#define FRAME_TEXT_COLS_TO_PIXEL_WIDTH(f, cols) \
  ((cols) * FRAME_COLUMN_WIDTH (f))

#define FRAME_TEXT_LINES_TO_PIXEL_HEIGHT(f, lines) \
  ((lines) * FRAME_LINE_HEIGHT (f) + FRAME_TOP_MARGIN_HEIGHT (f))

/* Return the row/column (zero-based) of the character cell containing
   the pixel on FRAME at Y/X.  */
#define FRAME_PIXEL_Y_TO_LINE(f, y) ((y) / FRAME_LINE_HEIGHT (f))

#define FRAME_PIXEL_X_TO_COL(f, x) ((x) / FRAME_COLUMN_WIDTH (f))

/* How many columns/rows of text can we fit in WIDTH/HEIGHT pixels on
   frame F (so we round down)?  */
#define FRAME_PIXEL_WIDTH_TO_TEXT_COLS(f, width) \
  ((width) / FRAME_COLUMN_WIDTH (f))

#define FRAME_PIXEL_HEIGHT_TO_TEXT_LINES(f, height)	\
  (((height) - FRAME_MARGIN_HEIGHT (f)) / FRAME_LINE_HEIGHT (f))

/* Return the pixel width/height of frame F with a text size of
   width/height.  */
#define FRAME_TEXT_TO_PIXEL_WIDTH(f, width) (width)

#define FRAME_TEXT_TO_PIXEL_HEIGHT(f, height) \
  ((height) + FRAME_MARGIN_HEIGHT (f))

/* Return the text width/height of frame F with a pixel size of
   width/height.  */
#define FRAME_PIXEL_TO_TEXT_WIDTH(f, width) (width)

#define FRAME_PIXEL_TO_TEXT_HEIGHT(f, height) \
  ((height) - FRAME_MARGIN_HEIGHT (f))

#define FRAME_INNER_WIDTH(f) FRAME_PIXEL_WIDTH (f)

#define FRAME_INNER_HEIGHT(f) \
  (FRAME_PIXEL_HEIGHT (f) - FRAME_MARGIN_HEIGHT (f))

/***********************************************************************
				Frame Parameters
 ***********************************************************************/

extern enum internal_border_part frame_internal_border_part (struct frame *f,
							     int x, int y);
extern bool frame_ancestor_p (struct frame *af, struct frame *df);

INLINE_HEADER_END

#endif /* not EMACS_FRAME_H */
