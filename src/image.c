/* Functions for image support.

Copyright (C) 1989-2026 Free Software Foundation, Inc.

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

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <unistd.h>
#include <stdlib.h>

/* Include this before including <setjmp.h> to work around bugs with
   older libpng; see Bug#17429.  */
#if defined HAVE_PNG
# include <png.h>
#endif

#include <setjmp.h>

#include <math.h>
#include <stdint.h>
#include <c-ctype.h>
#include <flexmember.h>

#include "lisp.h"
#include "frame.h"
#include "process.h"
#include "window.h"
#include "buffer.h"
#include "dispextern.h"
#include "blockinput.h"
#include "sysstdio.h"
#include "systime.h"
#include <epaths.h>
#include "coding.h"
#include "termhooks.h"
#include "font.h"

#ifdef HAVE_SYS_STAT_H
#include <sys/stat.h>
#endif /* HAVE_SYS_STAT_H */

#ifdef HAVE_SYS_TYPES_H
#include <sys/types.h>
#endif /* HAVE_SYS_TYPES_H */

#define RGB_TO_ULONG(r, g, b) (((r) << 16) | ((g) << 8) | (b))
#define ARGB_TO_ULONG(a, r, g, b) (((a) << 24) | ((r) << 16) | ((g) << 8) | (b))
#define RED_FROM_ULONG(color)	(((color) >> 16) & 0xff)
#define GREEN_FROM_ULONG(color)	(((color) >> 8) & 0xff)
#define BLUE_FROM_ULONG(color)	((color) & 0xff)
#define RED16_FROM_ULONG(color)		(RED_FROM_ULONG (color) * 0x101)
#define GREEN16_FROM_ULONG(color)	(GREEN_FROM_ULONG (color) * 0x101)
#define BLUE16_FROM_ULONG(color)	(BLUE_FROM_ULONG (color) * 0x101)

#define GET_PIXEL image_pix_context_get_pixel
#define PUT_PIXEL image_pix_container_put_pixel
#define NO_PIXMAP 0

#define PIX_MASK_RETAIN	0
#define PIX_MASK_DRAW	255

static unsigned long image_alloc_image_color (struct frame *, struct image *,
					      Lisp_Object, unsigned long);

struct canvas
{
  /* Linked list of canvases, see `canvas_list'.  */
  struct canvas *next;
  /* Memory buffer in ARGB32 format.  The same format on all platforms!  */
  uint32_t *data;
  /* Incremented if the canvas should be redrawn.  The value is always
     greater than 0.  */
  uint32_t refresh;
  /* Dimension of the canvas.  */
  int width, height;
};

static void canvas_prepare_for_display (struct frame *f, struct image *img);
static void canvas_free_unused (void);

#define XBM_BIT_SHUFFLE(b) (b)

static void image_disable_image (struct frame *, struct image *);
static void image_edge_detection (struct frame *, struct image *, Lisp_Object,
                                  Lisp_Object);

static double image_compute_scale (struct frame *f, Lisp_Object spec,
				   struct image *img);

static void init_color_table (void);
static unsigned long lookup_rgb_color (struct frame *f, int r, int g, int b);

#if defined (HAVE_WEBP) || defined (HAVE_GIF)
static void anim_prune_animation_cache (Lisp_Object);
#endif

static Emacs_Pix_Container
image_create_pix_container (unsigned int width, unsigned int height,
			    unsigned int depth)
{
  Emacs_Pix_Container pimg;

  pimg = xmalloc (sizeof (*pimg));
  pimg->width = width;
  pimg->height = height;
  pimg->bits_per_pixel = depth == 1 ? 8 : 32;
  pimg->bytes_per_line = width * (pimg->bits_per_pixel / CHAR_BIT);
  pimg->data = xmalloc (pimg->bytes_per_line * height);

  return pimg;
}

static void
image_pix_container_put_pixel (Emacs_Pix_Container image,
			       int x, int y, unsigned long pixel)
{
  if (image->bits_per_pixel == 32)
    ((uint32_t *)(image->data + y * image->bytes_per_line))[x] = pixel;
  else
    ((uint8_t *)(image->data + y * image->bytes_per_line))[x] = pixel;
}

static unsigned long
image_pix_context_get_pixel (Emacs_Pix_Context image, int x, int y)
{
  if (image->bits_per_pixel == 32)
    return ((uint32_t *)(image->data + y * image->bytes_per_line))[x];
  else
    return ((uint8_t *)(image->data + y * image->bytes_per_line))[x];
}

static Emacs_Pix_Container
image_pix_container_create_from_bitmap_data (char *data, unsigned int width,
					     unsigned int height,
					     unsigned long fg,
					     unsigned long bg)
{
  Emacs_Pix_Container pimg = image_create_pix_container (width, height, 0);
  int bytes_per_line = (width + (CHAR_BIT - 1)) / CHAR_BIT;

  for (int y = 0; y < height; y++)
    {
      for (int x = 0; x < width; x++)
	PUT_PIXEL (pimg, x, y,
		   (data[x / CHAR_BIT] >> (x % CHAR_BIT)) & 1 ? fg : bg);
      data += bytes_per_line;
    }

  return pimg;
}

/* Store into the red, green and blue members of each of the NCOLORS
   COLORS the components of its pixel value, which is 0xRRGGBB.  */

static void
image_query_colors (struct frame *f, Emacs_Color *colors, int ncolors)
{
  for (int i = 0; i < ncolors; i++)
    {
      unsigned long pixel = colors[i].pixel;
      colors[i].red = RED16_FROM_ULONG (pixel);
      colors[i].green = GREEN16_FROM_ULONG (pixel);
      colors[i].blue = BLUE16_FROM_ULONG (pixel);
    }
}

/* Look up the color NAME, which can be a color name or an RGB
   specification such as "#RRGGBB", and store its components into
   COLOR, with the pixel value 0xRRGGBB.  Value is true if NAME is a
   known color.  */

static bool
image_defined_color (struct frame *f, const char *name, Emacs_Color *color)
{
  /* Color names are case-insensitive and can contain spaces.  */
  USE_SAFE_ALLOCA;
  char *canon = SAFE_ALLOCA (strlen (name) + 1), *q = canon;
  for (const char *p = name; *p; p++)
    if (*p != ' ')
      *q++ = c_tolower (*p);
  *q = '\0';

  Lisp_Object values
    = safe_calln (Qtty_color_standard_values, build_string (canon));
  SAFE_FREE ();
  if (! (CONSP (values) && FIXNATP (XCAR (values))
	 && CONSP (XCDR (values)) && FIXNATP (XCAR (XCDR (values)))
	 && CONSP (XCDR (XCDR (values)))
	 && FIXNATP (XCAR (XCDR (XCDR (values))))))
    return false;

  color->red = XFIXNAT (XCAR (values));
  color->green = XFIXNAT (XCAR (XCDR (values)));
  color->blue = XFIXNAT (XCAR (XCDR (XCDR (values))));
  color->pixel = RGB_TO_ULONG (color->red >> 8, color->green >> 8,
			       color->blue >> 8);
  return true;
}

/* Return as 0xRRGGBB the color with pixel value PIXEL of a face on
   frame F.  BACKGROUND_P says whether it is a background color; it
   determines the color used for the terminal's unknown default
   colors.  */

static unsigned long
image_face_color (struct frame *f, unsigned long pixel, bool background_p)
{
  Emacs_Color color;
  Lisp_Object name = tty_color_name (f, pixel);

  if (STRINGP (name) && image_defined_color (f, SSDATA (name), &color))
    return color.pixel;

  /* Guess the terminal's default colors from the background mode.  */
  Lisp_Object frame;
  XSETFRAME (frame, f);
  bool light = EQ (Fframe_parameter (frame, Qbackground_mode), Qlight);
  return light == background_p ? 0xffffff : 0;
}

/* Store into COLOR the components of the background color of frame
   F.  */

static void
image_query_frame_background (struct frame *f, Emacs_Color *color)
{
  color->pixel = image_face_color (f, FRAME_BACKGROUND_PIXEL (f), true);
  color->red = RED16_FROM_ULONG (color->pixel);
  color->green = GREEN16_FROM_ULONG (color->pixel);
  color->blue = BLUE16_FROM_ULONG (color->pixel);
}

/* Free the pixel buffer PIMG.  */

static void
image_free_pix_container (Emacs_Pix_Container pimg)
{
  if (pimg)
    {
      xfree (pimg->data);
      xfree (pimg);
    }
}

/* Return the live frame FRAME, which must be a terminal frame.
   FRAME nil means the selected frame.  */

static struct frame *
decode_image_frame (Lisp_Object frame)
{
  struct frame *f = decode_live_frame (frame);
  if (!FRAME_TERMCAP_P (f))
    error ("Images can only be used on terminal frames");
  return f;
}

/* Return the number of character cells that image IMG, including its
   margins, covers horizontally (image_tty_columns) or vertically
   (image_tty_rows) on frame F.  */

int
image_tty_columns (struct frame *f, struct image *img)
{
  int cell_width, cell_height;
  frame_cell_pixel_size (f, &cell_width, &cell_height);
  int width = img->width + 2 * img->hmargin;
  return max (1, (width + cell_width - 1) / cell_width);
}

int
image_tty_rows (struct frame *f, struct image *img)
{
  int cell_width, cell_height;
  frame_cell_pixel_size (f, &cell_width, &cell_height);
  int height = img->height + 2 * img->vmargin;
  return max (1, (height + cell_height - 1) / cell_height);
}

typedef int image_fd;

/* Required for the definition of image_create_x_image_and_pixmap_1 below.  */
typedef void Picture;

static bool image_create_x_image_and_pixmap_1 (struct frame *, int, int, int,
                                               Emacs_Pix_Container *,
                                               Emacs_Pixmap *, Picture *);
static void image_destroy_x_image (Emacs_Pix_Container);

static Emacs_Pix_Container image_get_x_image (struct frame *, struct image *,
                                              bool);
static void image_unget_x_image (struct image *, bool, Emacs_Pix_Container);
#define image_get_x_image_or_dc(f, img, mask_p, dummy)	\
  image_get_x_image (f, img, mask_p)
#define image_unget_x_image_or_dc(img, mask_p, ximg, dummy)	\
  image_unget_x_image (img, mask_p, ximg)

/***********************************************************************
			    Image types
 ***********************************************************************/

/* Each image format (JPEG, TIFF, ...) supported is described by
   a structure of the type below.  */

struct image_type
{
  /* Index of a symbol uniquely identifying the image type, e.g., 'jpeg'.  */
  int type;

  /* Check that SPEC is a valid image specification for the given
     image type.  Value is true if SPEC is valid.  */
  bool (*valid_p) (Lisp_Object spec);

  /* Load IMG which is to be used on frame F from information contained
     in IMG->spec.  Value is true if successful.  */
  bool (*load_img) (struct frame *f, struct image *img);

  /* Free such resources of image IMG as are used on frame F.  */
  void (*free_img) (struct frame *f, struct image *img);

#  define IMAGE_TYPE_INIT(f)
};

/* Forward function prototypes.  */

static struct image_type const *lookup_image_type (Lisp_Object);
static void image_laplace (struct frame *, struct image *);
static void image_emboss (struct frame *, struct image *);
static void image_build_heuristic_mask (struct frame *, struct image *,
                                    Lisp_Object);

static void
add_image_type (Lisp_Object type)
{
  Vimage_types = Fcons (type, Vimage_types);
}


/* Value is true if OBJECT is a valid Lisp image specification.  A
   valid image specification is a list whose car is the symbol
   `image', and whose rest is a property list.  The property list must
   contain a value for key `:type'.  That value must be the name of a
   supported image type.  The rest of the property list depends on the
   image type.  */

bool
valid_image_p (Lisp_Object object)
{
  if (IMAGEP (object))
    {
      Lisp_Object tail = XCDR (object);
      FOR_EACH_TAIL_SAFE (tail)
	{
	  if (EQ (XCAR (tail), QCtype))
	    {
	      tail = XCDR (tail);
	      if (CONSP (tail))
		{
		  struct image_type const *type =
		    lookup_image_type (XCAR (tail));
		  if (type)
		    return type->valid_p (object);
		}
	      break;
	    }
	  tail = XCDR (tail);
	  if (! CONSP (tail))
	    return false;
	}
    }

  return false;
}

/* Log error message with format string FORMAT and trailing arguments.
   Signaling an error, e.g. when an image cannot be loaded, is not a
   good idea because this would interrupt redisplay, and the error
   message display would lead to another redisplay.  This function
   therefore simply displays a message.  */

static void
image_error (const char *format, ...)
{
  va_list ap;
  va_start (ap, format);
  vadd_to_log (format, ap);
  va_end (ap);
}

static void
image_invalid_data_error (Lisp_Object data)
{
  image_error ("Invalid image data `%s'", data);
}

static void
image_not_found_error (Lisp_Object filename)
{
  image_error ("Cannot find image file `%s'", filename);
}

static void
image_size_error (void)
{
  image_error ("Invalid image size (see `max-image-size')");
}


/***********************************************************************
			 Image specifications
 ***********************************************************************/

enum image_value_type
{
  IMAGE_DONT_CHECK_VALUE_TYPE,
  IMAGE_STRING_VALUE,
  IMAGE_STRING_OR_NIL_VALUE,
  IMAGE_SYMBOL_VALUE,
  IMAGE_POSITIVE_INTEGER_VALUE,
  IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR,
  IMAGE_NON_NEGATIVE_INTEGER_VALUE,
  IMAGE_ASCENT_VALUE,
  IMAGE_INTEGER_VALUE,
  IMAGE_FUNCTION_VALUE,
  IMAGE_NUMBER_VALUE,
  IMAGE_BOOL_VALUE
};

/* Structure used when parsing image specifications.  */

struct image_keyword
{
  /* Name of keyword.  */
  const char *name;

  /* The type of value allowed.  */
  enum image_value_type type;

  /* True means key must be present.  */
  bool mandatory_p;

  /* True means key is present.
     Also used to recognize duplicate keywords in a property list.  */
  bool count;

  /* The value that was found.  */
  Lisp_Object value;
};


/* Parse image spec SPEC according to KEYWORDS.  A valid image spec
   has the format (image KEYWORD VALUE ...).  One of the keyword/
   value pairs must be `:type TYPE'.  KEYWORDS is a vector of
   image_keywords structures of size NKEYWORDS describing other
   allowed keyword/value pairs.  Value is true if SPEC is valid.  */

static bool
parse_image_spec (Lisp_Object spec, struct image_keyword *keywords,
		  int nkeywords, Lisp_Object type)
{
  int i;
  Lisp_Object plist;

  if (!IMAGEP (spec))
    return false;

  plist = XCDR (spec);
  FOR_EACH_TAIL_SAFE (plist)
    {
      Lisp_Object key, value;

      /* First element of a pair must be a symbol.  */
      key = XCAR (plist);
      plist = XCDR (plist);
      if (!SYMBOLP (key))
	return false;

      /* There must follow a value.  */
      if (!CONSP (plist))
	return false;
      value = XCAR (plist);

      /* Find key in KEYWORDS.  Error if not found.  */
      for (i = 0; i < nkeywords; ++i)
	if (strcmp (keywords[i].name, SSDATA (SYMBOL_NAME (key))) == 0)
	  break;

      if (i == nkeywords)
	goto maybe_done;

      /* Record that we recognized the keyword.  If a keyword
	 was found more than once, it's an error.  */
      keywords[i].value = value;
      if (keywords[i].count)
	return false;
      keywords[i].count = true;

      /* Check type of value against allowed type.  */
      switch (keywords[i].type)
	{
	case IMAGE_STRING_VALUE:
	  if (!STRINGP (value))
	    return false;
	  break;

	case IMAGE_STRING_OR_NIL_VALUE:
	  if (!STRINGP (value) && !NILP (value))
	    return false;
	  break;

	case IMAGE_SYMBOL_VALUE:
	  if (!SYMBOLP (value))
	    return false;
	  break;

	case IMAGE_POSITIVE_INTEGER_VALUE:
	  if (! RANGED_FIXNUMP (1, value, INT_MAX))
	    return false;
	  break;

	case IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR:
	  if (RANGED_FIXNUMP (0, value, INT_MAX))
	    break;
	  if (CONSP (value)
	      && RANGED_FIXNUMP (0, XCAR (value), INT_MAX)
	      && RANGED_FIXNUMP (0, XCDR (value), INT_MAX))
	    break;
	  return false;

	case IMAGE_ASCENT_VALUE:
	  if (SYMBOLP (value) && EQ (value, Qcenter))
	    break;
	  else if (RANGED_FIXNUMP (0, value, 100))
	    break;
	  return false;

	case IMAGE_NON_NEGATIVE_INTEGER_VALUE:
	  /* Unlike the other integer-related cases, this one does not
	     verify that VALUE fits in 'int'.  This is because callers
	     want EMACS_INT.  */
	  if (!FIXNATP (value))
	    return false;
	  break;

	case IMAGE_DONT_CHECK_VALUE_TYPE:
	  break;

	case IMAGE_FUNCTION_VALUE:
	  value = indirect_function (value);
	  if (FUNCTIONP (value))
	    break;
	  return false;

	case IMAGE_NUMBER_VALUE:
	  if (! NUMBERP (value))
	    return false;
	  break;

	case IMAGE_INTEGER_VALUE:
	  if (! TYPE_RANGED_FIXNUMP (int, value))
	    return false;
	  break;

	case IMAGE_BOOL_VALUE:
	  if (!NILP (value) && !EQ (value, Qt))
	    return false;
	  break;

	default:
	  emacs_abort ();
	  break;
	}

      if (EQ (key, QCtype)
	  && !EQ (type, value))
	return false;

    maybe_done:
      if (NILP (XCDR (plist)))
	{
	  /* Check that all mandatory fields are present.  */
	  for (i = 0; i < nkeywords; ++i)
	    if (keywords[i].mandatory_p && keywords[i].count == 0)
	      return false;

	  return true;
	}
    }

  return false;
}


/* Return the value of KEY in image specification SPEC.  Value is nil
   if KEY is not present in SPEC.  Set *FOUND depending on whether KEY
   was found in SPEC.  */

Lisp_Object
image_spec_value (Lisp_Object spec, Lisp_Object key, bool *found)
{
  Lisp_Object tail;

  eassert (valid_image_p (spec));

  tail = XCDR (spec);
  FOR_EACH_TAIL_SAFE (tail)
    {
      if (EQ (XCAR (tail), key))
	{
	  if (found)
	    *found = 1;
	  return XCAR (XCDR (tail));
	}
      tail = XCDR (tail);
      if (! CONSP (tail))
	break;
    }

  if (found)
    *found = 0;
  return Qnil;
}


DEFUN ("image-size", Fimage_size, Simage_size, 1, 3, 0,
       doc: /* Return the size of image SPEC as pair (WIDTH . HEIGHT).
PIXELS non-nil means return the size in pixels, otherwise return the
size in canonical character units.

FRAME is the frame on which the image will be displayed.  FRAME nil
or omitted means use the selected frame.

Calling this function will result in the image being stored in the
image cache.  If this is not desirable, call `image-flush' after
calling this function.  */)
  (Lisp_Object spec, Lisp_Object pixels, Lisp_Object frame)
{
  Lisp_Object size;

  size = Qnil;
  if (valid_image_p (spec))
    {
      struct frame *f = decode_image_frame (frame);
      ptrdiff_t id = lookup_image (f, spec, -1);
      struct image *img = IMAGE_FROM_ID (f, id);
      /* A pixel of a terminal frame is a character cell, so both
	 forms of the size are in cells.  */
      int width = image_tty_columns (f, img);
      int height = image_tty_rows (f, img);

      if (NILP (pixels))
	size = Fcons (make_float ((double) width / FRAME_COLUMN_WIDTH (f)),
		      make_float ((double) height / FRAME_LINE_HEIGHT (f)));
      else
	size = Fcons (make_fixnum (width), make_fixnum (height));
    }
  else
    error ("Invalid image specification");

  return size;
}


DEFUN ("image-mask-p", Fimage_mask_p, Simage_mask_p, 1, 2, 0,
       doc: /* Return t if image SPEC has a mask bitmap.
FRAME is the frame on which the image will be displayed.  FRAME nil
or omitted means use the selected frame.  */)
  (Lisp_Object spec, Lisp_Object frame)
{
  Lisp_Object mask;

  mask = Qnil;
  if (valid_image_p (spec))
    {
      struct frame *f = decode_image_frame (frame);
      ptrdiff_t id = lookup_image (f, spec, -1);
      struct image *img = IMAGE_FROM_ID (f, id);
      if (img->mask)
	mask = Qt;
    }
  else
    error ("Invalid image specification");

  return mask;
}

DEFUN ("image-metadata", Fimage_metadata, Simage_metadata, 1, 2, 0,
       doc: /* Return metadata for image SPEC.
FRAME is the frame on which the image will be displayed.  FRAME nil
or omitted means use the selected frame.  */)
  (Lisp_Object spec, Lisp_Object frame)
{
  Lisp_Object ext;

  ext = Qnil;
  if (valid_image_p (spec))
    {
      struct frame *f = decode_image_frame (frame);
      ptrdiff_t id = lookup_image (f, spec, -1);
      struct image *img = IMAGE_FROM_ID (f, id);
      ext = img->lisp_data;
    }

  return ext;
}


/***********************************************************************
		 Image type independent image structures
 ***********************************************************************/

#define MAX_IMAGE_SIZE 10.0
/* Allocate and return a new image structure for image specification
   SPEC.  SPEC has a hash value of HASH.  */

static struct image *
make_image (Lisp_Object spec, EMACS_UINT hash)
{
  struct image *img = xzalloc (sizeof *img);
  Lisp_Object file = image_spec_value (spec, QCfile, NULL);

  eassert (valid_image_p (spec));
  img->dependencies = NILP (file) ? Qnil : list1 (file);
  img->type = lookup_image_type (image_spec_value (spec, QCtype, NULL));
  eassert (img->type != NULL);
  img->spec = spec;
  img->lisp_data = Qnil;
  img->tty_layout = Qnil;
  img->ascent = DEFAULT_IMAGE_ASCENT;
  img->hash = hash;
  img->corners[BOT_CORNER] = -1;  /* Full image */
  return img;
}


/* Free image IMG which was used on frame F, including its resources.  */

static void
free_image (struct frame *f, struct image *img)
{
  if (img)
    {
      struct image_cache *c = FRAME_IMAGE_CACHE (f);

      /* Remove IMG from the hash table of its cache.  */
      if (img->prev)
	img->prev->next = img->next;
      else
	c->buckets[img->hash % IMAGE_CACHE_BUCKETS_SIZE] = img->next;

      if (img->next)
	img->next->prev = img->prev;

      c->images[img->id] = NULL;

      /* Free resources, then free IMG.  */
      tty_free_image_graphics (f, img);
      img->type->free_img (f, img);

      xfree (img->face_font_family);
      xfree (img);
    }
}

/* Return true if the given widths and heights are valid for display.  */

static bool
check_image_size (struct frame *f, int width, int height)
{
  int w, h;

  if (width <= 0 || height <= 0)
    return 0;

  if (FIXNUMP (Vmax_image_size))
    return (width <= XFIXNUM (Vmax_image_size)
	    && height <= XFIXNUM (Vmax_image_size));
  else if (FLOATP (Vmax_image_size))
    {
      if (f != NULL)
	{
	  int cell_width, cell_height;
	  frame_cell_pixel_size (f, &cell_width, &cell_height);
	  w = FRAME_PIXEL_WIDTH (f) * cell_width;
	  h = FRAME_PIXEL_HEIGHT (f) * cell_height;
	}
      else
	w = h = 1024;  /* Arbitrary size for unknown frame. */
      return (width <= XFLOAT_DATA (Vmax_image_size) * w
	      && height <= XFLOAT_DATA (Vmax_image_size) * h);
    }
  else
    return 1;
}

/* Prepare image IMG for display on frame F.  Must be called before
   drawing an image.  */

void
prepare_image_for_display (struct frame *f, struct image *img)
{
  /* We're about to display IMG, so set its timestamp to `now'.  */
  img->timestamp = current_timespec ();

  /* If IMG doesn't have a pixmap yet, load it now, using the image
     type dependent loader function.  */
  if (img->pixmap == NO_PIXMAP && !img->load_failed_p)
    img->load_failed_p = ! img->type->load_img (f, img);

  if (!img->load_failed_p)
    {
      block_input ();
      /* Fill in the background/background_transparent field while
	 we have img->pixmap->data/img->mask->data.  */
      IMAGE_BACKGROUND (img, f, img->pixmap);
      IMAGE_BACKGROUND_TRANSPARENT (img, f, img->mask);
      unblock_input ();
    }

  /* Update image pixmap from canvas pixel buffer if refresh counter has
     been updated.  For canvases the refresh counter is always >= 1.  */
  if (img->refresh
      && EQ (image_spec_value (img->spec, QCtype, NULL), Qcanvas)
      && img->refresh != ((struct canvas *) XFIXNUMPTR (img->lisp_data))->refresh)
    canvas_prepare_for_display (f, img);
}


/* Value is the number of pixels for the ascent of image IMG when
   drawn in face FACE.  */

int
image_ascent (struct image *img, struct face *face, struct glyph_slice *slice)
{
  int height;
  int ascent;

  if (slice->height == img->height)
    height = img->height + img->vmargin;
  else if (slice->y == 0)
    height = slice->height + img->vmargin;
  else
    height = slice->height;

  if (img->ascent == CENTERED_IMAGE_ASCENT)
    {
      if (face->font)
	{
	  /* This expression is arranged so that if the image can't be
	     exactly centered, it will be moved slightly up.  This is
	     because a typical font is `top-heavy' (due to the presence
	     uppercase letters), so the image placement should err towards
	     being top-heavy too.  It also just generally looks better.  */
	  ascent = (height + FONT_BASE (face->font)
                    - FONT_DESCENT (face->font) + 1) / 2;
	}
      else
	ascent = height / 2;
    }
  else
    ascent = height * (img->ascent / 100.0);

  return ascent;
}


/* Image background colors.  */

/* Find the "best" corner color of a bitmap.
   On W32, PIMG is assumed to a device context with the bitmap selected.  */

static RGB_PIXEL_COLOR
four_corners_best (Emacs_Pix_Context pimg, int *corners,
		   unsigned long width, unsigned long height)
{
  RGB_PIXEL_COLOR corner_pixels[4];
  RGB_PIXEL_COLOR best UNINIT;
  int i, best_count;

  /* Sometimes the Cairo codepath calls this function *after* the image
     sizes have been modified by native-transforms, so the pimg
     dimensions don't match WIDTH and HEIGHT.  */
  width = pimg->width;
  height = pimg->height;

  if (corners && corners[BOT_CORNER] >= 0)
    {
      /* Get the colors at the corner_pixels of pimg.  */
      corner_pixels[0] = GET_PIXEL (pimg, corners[LEFT_CORNER], corners[TOP_CORNER]);
      corner_pixels[1] = GET_PIXEL (pimg, corners[RIGHT_CORNER] - 1, corners[TOP_CORNER]);
      corner_pixels[2] = GET_PIXEL (pimg, corners[RIGHT_CORNER] - 1, corners[BOT_CORNER] - 1);
      corner_pixels[3] = GET_PIXEL (pimg, corners[LEFT_CORNER], corners[BOT_CORNER] - 1);
    }
  else

    {
      /* Get the colors at the corner_pixels of pimg.  */
      corner_pixels[0] = GET_PIXEL (pimg, 0, 0);
      corner_pixels[1] = GET_PIXEL (pimg, width - 1, 0);
      corner_pixels[2] = GET_PIXEL (pimg, width - 1, height - 1);
      corner_pixels[3] = GET_PIXEL (pimg, 0, height - 1);
    }
  /* Choose the most frequently found color as background.  */
  for (i = best_count = 0; i < 4; ++i)
    {
      int j, n;

      for (j = n = 0; j < 4; ++j)
	if (corner_pixels[i] == corner_pixels[j])
	  ++n;

      if (n > best_count)
	best = corner_pixels[i], best_count = n;
    }

  return best;
}

static Lisp_Object
make_color_name (unsigned int red, unsigned int green, unsigned int blue)
{
  return make_formatted_string ("#%04x%04x%04x", red, green, blue);
}

/* Return the `background' field of IMG.  If IMG doesn't have one yet,
   it is guessed heuristically.  If non-zero, XIMG is an existing
   Emacs_Pix_Context object (device context with the image selected on
   W32) to use for the heuristic.  */

RGB_PIXEL_COLOR
image_background (struct image *img, struct frame *f, Emacs_Pix_Context pimg)
{
  if (! img->background_valid)
    /* IMG doesn't have a background yet, try to guess a reasonable value.  */
    {
      bool free_pimg = !pimg;

      if (free_pimg)
	pimg = image_get_x_image_or_dc (f, img, 0, &prev);

      RGB_PIXEL_COLOR bg
	= four_corners_best (pimg, img->corners, img->width, img->height);
      Lisp_Object color_name = make_color_name (RED16_FROM_ULONG (bg),
						GREEN16_FROM_ULONG (bg),
						BLUE16_FROM_ULONG (bg));
      bg = image_alloc_image_color (f, img, color_name, 0);
      img->background = bg;

      if (free_pimg)
	image_unget_x_image_or_dc (img, 0, pimg, prev);

      img->background_valid = 1;
    }

  return img->background;
}

/* Return the `background_transparent' field of IMG.  If IMG doesn't
   have one yet, it is guessed heuristically.  If non-zero, MASK is an
   existing Emacs_Pix_Context (XImage* on X) object to use for the
   heuristic.  */

int
image_background_transparent (struct image *img, struct frame *f,
                              Emacs_Pix_Context mask)
{
  if (! img->background_transparent_valid)
    /* IMG doesn't have a background yet, try to guess a reasonable value.  */
    {
      if (img->mask)
	{
	  bool free_mask = !mask;

	  if (free_mask)
	    mask = image_get_x_image_or_dc (f, img, 1, &prev);

	  img->background_transparent
	    = (four_corners_best (mask, img->corners, img->width, img->height) == PIX_MASK_RETAIN);

	  if (free_mask)
	    image_unget_x_image_or_dc (img, 1, mask, prev);
	}
      else
	img->background_transparent = 0;

      img->background_transparent_valid = 1;
    }

  return img->background_transparent;
}

/***********************************************************************
		  Helper functions for X image types
 ***********************************************************************/

/* Clear X resources of image IMG on frame F according to FLAGS.
   FLAGS is bitwise-or of the following masks:
   CLEAR_IMAGE_PIXMAP free the pixmap if any.
   CLEAR_IMAGE_MASK means clear the mask pixmap if any.
   CLEAR_IMAGE_COLORS means free colors allocated for the image, if
     any.  */

#define CLEAR_IMAGE_PIXMAP	(1 << 0)
#define CLEAR_IMAGE_MASK	(1 << 1)
#define CLEAR_IMAGE_COLORS	(1 << 2)

static void
image_clear_image_1 (struct frame *f, struct image *img, int flags)
{
  if (flags & CLEAR_IMAGE_PIXMAP)
    {
      if (img->pixmap)
	{
	  image_free_pix_container (img->pixmap);
	  img->pixmap = NO_PIXMAP;
	  /* NOTE (HAVE_NS): background color is NOT an indexed color! */
	  img->background_valid = 0;
	}
    }

  if (flags & CLEAR_IMAGE_MASK)
    {
      if (img->mask)
	{
	  image_free_pix_container (img->mask);
	  img->mask = NO_PIXMAP;
	  img->background_transparent_valid = 0;
	}
    }

  if ((flags & CLEAR_IMAGE_COLORS) && img->ncolors)
    {
      /* W32_TODO: color table support.  */
      xfree (img->colors);
      img->colors = NULL;
      img->ncolors = 0;
    }

  if (flags & (CLEAR_IMAGE_PIXMAP | CLEAR_IMAGE_MASK))
    {
      xfree (img->rgba);
      img->rgba = NULL;
      /* The terminal must be sent the new pixels.  */
      img->tty_graphics_generation = 0;
    }
}

/* Free X resources of image IMG which is used on frame F.  */

static void
image_clear_image (struct frame *f, struct image *img)
{
  img->lisp_data = Qnil;
  block_input ();
  image_clear_image_1 (f, img,
		       (CLEAR_IMAGE_PIXMAP
			| CLEAR_IMAGE_MASK
			| CLEAR_IMAGE_COLORS));
  unblock_input ();
}

/* Return the pixels of image IMG as straight (not premultiplied)
   8-bit RGBA, row by row with no padding.  Store the dimensions of
   the pixel data in *WIDTH and *HEIGHT; they are those of the decoded
   image, which can differ from IMG->width and IMG->height when IMG is
   displayed scaled.  The data is owned by IMG and stays valid until
   the image's pixmap is freed.  Value is NULL if IMG has no pixels.  */

unsigned char *
image_rgba_data (struct image *img, int *width, int *height)
{
  Emacs_Pix_Container pimg = img->pixmap;
  Emacs_Pix_Container mask = img->mask;

  if (!pimg || !pimg->data)
    return NULL;

  *width = pimg->width;
  *height = pimg->height;

  if (!img->rgba)
    {
      unsigned char *p = xmalloc (4 * (size_t) pimg->width * pimg->height);
      img->rgba = p;
      for (int y = 0; y < pimg->height; y++)
	for (int x = 0; x < pimg->width; x++)
	  {
	    unsigned long color = GET_PIXEL (pimg, x, y);
	    *p++ = RED_FROM_ULONG (color);
	    *p++ = GREEN_FROM_ULONG (color);
	    *p++ = BLUE_FROM_ULONG (color);
	    *p++ = mask && mask->data ? GET_PIXEL (mask, x, y) : 0xff;
	  }
    }

  return img->rgba;
}


/* Allocate color COLOR_NAME for image IMG on frame F.  If color
   cannot be allocated, use DFLT.  Add a newly allocated color to
   IMG->colors, so that it can be freed again.  Value is the pixel
   color.  */

static unsigned long
image_alloc_image_color (struct frame *f, struct image *img,
                         Lisp_Object color_name, unsigned long dflt)
{
  Emacs_Color color;
  unsigned long result;

  eassert (STRINGP (color_name));

  if (image_defined_color (f, SSDATA (color_name), &color)
      && img->ncolors < min (min (PTRDIFF_MAX, SIZE_MAX) / sizeof *img->colors,
			     INT_MAX))
    {
      /* This isn't called frequently so we get away with simply
	 reallocating the color vector to the needed size, here.  */
      ptrdiff_t ncolors = img->ncolors + 1;
      img->colors = xrealloc (img->colors, ncolors * sizeof *img->colors);
      img->colors[ncolors - 1] = color.pixel;
      img->ncolors = ncolors;
      result = color.pixel;
    }
  else
    result = dflt;

  return result;
}



/***********************************************************************
			     Image Cache
 ***********************************************************************/

static void cache_image (struct frame *f, struct image *img);

/* Return a new, initialized image cache that is allocated from the
   heap.  Call free_image_cache to free an image cache.  */

struct image_cache *
make_image_cache (void)
{
  struct image_cache *c = xmalloc (sizeof *c);

  c->size = 50;
  c->used = c->refcount = 0;
  c->images = xmalloc (c->size * sizeof *c->images);
  c->buckets = xzalloc (IMAGE_CACHE_BUCKETS_SIZE * sizeof *c->buckets);
  /* This value should never be encountered.  */
  c->scaling_col_width = -1;
  return c;
}

/* Find an image matching SPEC in the cache, and return it.  If no
   image is found, return NULL.  */
static struct image *
search_image_cache (struct frame *f, Lisp_Object spec, EMACS_UINT hash,
                    unsigned long foreground, unsigned long background,
                    int font_size, char *font_family, bool ignore_colors)
{
  struct image *img;
  struct image_cache *c = FRAME_IMAGE_CACHE (f);
  int i = hash % IMAGE_CACHE_BUCKETS_SIZE;

  if (!c) return NULL;

  /* If the image spec does not specify a background color, the cached
     image must have the same background color as the current frame.
     The foreground color must also match, for the sake of monochrome
     images.

     In fact, we could ignore the foreground color matching condition
     for color images, or if the image spec specifies :foreground;
     similarly we could ignore the background color matching condition
     for formats that don't use transparency (such as jpeg), or if the
     image spec specifies :background.  However, the extra memory
     usage is probably negligible in practice, so we don't bother.  */

  double scale = image_compute_scale (f, spec, NULL);

  for (img = c->buckets[i]; img; img = img->next)
    if (img->hash == hash
	&& !NILP (Fequal (img->spec, spec))
	&& scale == img->scale
	&& (ignore_colors || (img->face_foreground == foreground
                              && img->face_background == background
			      && img->face_font_size == font_size
			      && (font_family
				  &&!strcmp (font_family, img->face_font_family)))))
      break;
  return img;
}


/* Filter out image elements that don't affect display, but will
   disrupt finding the image in the cache.  This should perhaps be
   user-configurable, but for now it's hard-coded (but new elements
   can be added at will).  */
static Lisp_Object
filter_image_spec (Lisp_Object spec)
{
  Lisp_Object out = Qnil;

  bool is_canvas = EQ (image_spec_value (spec, QCtype, NULL), Qcanvas);

  /* Skip past the `image' element.  */
  if (CONSP (spec))
    spec = XCDR (spec);

  while (CONSP (spec))
    {
      Lisp_Object key = XCAR (spec);
      spec = XCDR (spec);
      if (CONSP (spec))
	{
	  Lisp_Object value = XCAR (spec);
	  spec = XCDR (spec);

	  /* Some animation-related data doesn't affect display, but
	     breaks the image cache.  Furthermore for canvases do not
	     check the data for equality, such that data can be changed
	     via mutation to refresh the canvas.  Filter these keys out.
	  */
	  if (!(is_canvas ? EQ (key, QCdata) :
		(EQ (key, QCanimate_buffer)
		 || EQ (key, QCanimate_tardiness)
		 || EQ (key, QCanimate_position))))
	    {
	      out = Fcons (value, out);
	      out = Fcons (key, out);
	    }
	}
    }
  return out;
}

/* Search frame F for an image with spec SPEC, and free it.  */

static void
uncache_image (struct frame *f, Lisp_Object spec)
{
  struct image *img;
  EMACS_UINT hash = sxhash (filter_image_spec (spec));

  /* Because the background colors are based on the current face, we
     can have multiple copies of an image with the same spec. We want
     to remove them all to ensure the user doesn't see an old version
     of the image when the face changes.  */
  while ((img = search_image_cache (f, spec, hash, 0, 0, 0, NULL, true)))
    {
      free_image (f, img);
      /* As display glyphs may still be referring to the image ID, we
	 must garbage the frame (Bug#6426).  */
      SET_FRAME_GARBAGED (f);
    }
}


/* Free image cache of frame F.  Be aware that X frames share images
   caches.  */

void
free_image_cache (struct frame *f)
{
  struct image_cache *c = FRAME_IMAGE_CACHE (f);
  ptrdiff_t i;

  /* This function assumes the caller already verified that the frame's
     image cache is non-NULL.  */
  eassert (c);
  /* Cache should not be referenced by any frame when freed.  */
  eassert (c->refcount == 0);

  for (i = 0; i < c->used; ++i)
    free_image (f, c->images[i]);
  xfree (c->images);
  xfree (c->buckets);
  xfree (c);
}

/* Clear image cache of frame F.  FILTER=t means free all images.
   FILTER=nil means clear only images that haven't been
   displayed for some time.
   Else, only free the images which have FILTER in their `dependencies'.
   Should be called from time to time to reduce the number of loaded images.
   If image-cache-eviction-delay is non-nil, this frees images in the cache
   which weren't displayed for at least that many seconds.  */

void
clear_image_cache (struct frame *f, Lisp_Object filter)
{
  struct image_cache *c = FRAME_IMAGE_CACHE (f);

  if (c && !f->inhibit_clear_image_cache)
    {
      ptrdiff_t i, nfreed = 0;

      /* Block input so that we won't be interrupted by a SIGIO
	 while being in an inconsistent state.  */
      block_input ();

      if (!NILP (filter))
	{
	  /* Filter image cache.  */
	  for (i = 0; i < c->used; ++i)
	    {
	      struct image *img = c->images[i];
	      if (img && (EQ (Qt, filter)
			  || !NILP (Fmember (filter, img->dependencies))))
		{
		  free_image (f, img);
		  ++nfreed;
		}
	    }
	}
      else if (FIXNUMP (Vimage_cache_eviction_delay))
	{
	  /* Free cache based on timestamp.  */
	  struct timespec old, t;
	  double delay;
	  ptrdiff_t nimages = 0;

	  for (i = 0; i < c->used; ++i)
	    if (c->images[i])
	      nimages++;

	  /* If the number of cached images has grown unusually large,
	     decrease the cache eviction delay (Bug#6230).  */
	  delay = XFIXNUM (Vimage_cache_eviction_delay);
	  if (nimages > 40)
	    delay = 1600 * delay / nimages / nimages;
	  delay = max (delay, 1);

	  t = current_timespec ();
	  old = timespec_sub (t, dtotimespec (delay));

	  for (i = 0; i < c->used; ++i)
	    {
	      struct image *img = c->images[i];
	      if (img && timespec_cmp (img->timestamp, old) < 0)
		{
		  free_image (f, img);
		  ++nfreed;
		}
	    }
	}

      /* We may be clearing the image cache because, for example,
	 Emacs was iconified for a longer period of time.  In that
	 case, current matrices may still contain references to
	 images freed above.  So, clear these matrices.  */
      if (nfreed)
	{
	  Lisp_Object tail, frame;

	  FOR_EACH_FRAME (tail, frame)
	    {
	      struct frame *fr = XFRAME (frame);
	      if (FRAME_IMAGE_CACHE (fr) == c)
		clear_current_matrices (fr);
	    }

	  windows_or_buffers_changed = 19;
	}

      unblock_input ();
    }
}

void
clear_image_caches (Lisp_Object filter)
{
  /* FIXME: We want to do
   * struct terminal *t;
   * for (t = terminal_list; t; t = t->next_terminal)
   *   clear_image_cache (t, filter); */
  Lisp_Object tail, frame;
  FOR_EACH_FRAME (tail, frame)
    if (FRAME_TERMCAP_P (XFRAME (frame)))
      clear_image_cache (XFRAME (frame), filter);
}

DEFUN ("clear-image-cache", Fclear_image_cache, Sclear_image_cache,
       0, 2, 0,
       doc: /* Clear the image and animation caches.
FILTER nil or a frame means clear all images in the selected frame.
FILTER t means clear the image caches of all frames.
Anything else means clear only those images that refer to FILTER,
which is then usually a filename.

This function also clears the image animation cache.
ANIMATION-FILTER nil means clear all animation cache entries.
Otherwise, clear the image spec `eq' to ANIMATION-FILTER only
from the animation cache, and do not clear any image caches.
This can help reduce memory usage after an animation is stopped
but the image is still displayed.  */)
  (Lisp_Object filter, Lisp_Object animation_filter)
{
  if (!NILP (animation_filter))
    {
      /* IMAGEP?  */
      CHECK_CONS (animation_filter);
#if defined (HAVE_WEBP) || defined (HAVE_GIF)
      /* FIXME: Implement the ImageMagick case.  */
      anim_prune_animation_cache (XCDR (animation_filter));
#endif
      return Qnil;
    }

  if (! (NILP (filter) || FRAMEP (filter)))
    clear_image_caches (filter);
  else
    clear_image_cache (decode_image_frame (filter), Qt);

  /* Also clear the animation caches.  */
  image_prune_animation_caches (true);

  canvas_free_unused ();

  return Qnil;
}

static intptr_t
image_size_in_bytes (struct image *img)
{
  intptr_t size = 0;

  Emacs_Pixmap pm = img->pixmap;
  if (pm)
    size += pm->height * (ptrdiff_t) {pm->bytes_per_line};
  Emacs_Pixmap msk = img->mask;
  if (msk)
    size += msk->height * (ptrdiff_t) {msk->bytes_per_line};

  return size;
}

static intptr_t
image_frame_cache_size (struct frame *f)
{
  struct image_cache *c = FRAME_IMAGE_CACHE (f);
  if (!c)
    return 0;

  intptr_t total = 0;
  for (ptrdiff_t i = 0; i < c->used; ++i)
    {
      struct image *img = c->images[i];
      total += img ? image_size_in_bytes (img) : 0;
    }
  return total;
}

DEFUN ("image-flush", Fimage_flush, Simage_flush,
       1, 2, 0,
       doc: /* Flush the image with specification SPEC on frame FRAME.
This removes the image from the Emacs image cache.  If SPEC specifies
an image file, the next redisplay of this image will read from the
current contents of that file.

FRAME nil or omitted means use the selected frame.
FRAME t means refresh the image on all frames.  */)
  (Lisp_Object spec, Lisp_Object frame)
{
  if (!valid_image_p (spec))
    error ("Invalid image specification");

  if (EQ (frame, Qt))
    {
      Lisp_Object tail;
      FOR_EACH_FRAME (tail, frame)
	{
	  struct frame *f = XFRAME (frame);
	  if (FRAME_TERMCAP_P (f))
	    uncache_image (f, spec);
	}
    }
  else
    uncache_image (decode_image_frame (frame), spec);

  return Qnil;
}


/* Compute masks and transform image IMG on frame F, as specified
   by the image's specification,  */

static void
postprocess_image (struct frame *f, struct image *img)
{
  /* Manipulation of the image's mask.  */
  if (img->pixmap)
    {
      Lisp_Object conversion, spec;
      Lisp_Object mask;

      spec = img->spec;

      /* `:heuristic-mask t'
	 `:mask heuristic'
	 means build a mask heuristically.
	 `:heuristic-mask (R G B)'
	 `:mask (heuristic (R G B))'
	 means build a mask from color (R G B) in the
	 image.
	 `:mask nil'
	 means remove a mask, if any.  */

      mask = image_spec_value (spec, QCheuristic_mask, NULL);
      if (!NILP (mask))
	image_build_heuristic_mask (f, img, mask);
      else
	{
	  bool found_p;

	  mask = image_spec_value (spec, QCmask, &found_p);

	  if (EQ (mask, Qheuristic))
	    image_build_heuristic_mask (f, img, Qt);
	  else if (CONSP (mask)
		   && EQ (XCAR (mask), Qheuristic))
	    {
	      if (CONSP (XCDR (mask)))
		image_build_heuristic_mask (f, img, XCAR (XCDR (mask)));
	      else
		image_build_heuristic_mask (f, img, XCDR (mask));
	    }
	  else if (NILP (mask) && found_p && img->mask)
	    image_clear_image_1 (f, img, CLEAR_IMAGE_MASK);
	}


      /* Should we apply an image transformation algorithm?  */
      conversion = image_spec_value (spec, QCconversion, NULL);
      if (EQ (conversion, Qdisabled))
	image_disable_image (f, img);
      else if (EQ (conversion, Qlaplace))
	image_laplace (f, img);
      else if (EQ (conversion, Qemboss))
	image_emboss (f, img);
      else if (CONSP (conversion)
	       && EQ (XCAR (conversion), Qedge_detection))
	{
	  Lisp_Object tem;
	  tem = XCDR (conversion);
	  if (CONSP (tem))
	    image_edge_detection (f, img,
                                  plist_get (tem, QCmatrix),
                                  plist_get (tem, QCcolor_adjustment));
	}
    }
}

/* Scale an image size by returning SIZE / DIVISOR * MULTIPLIER,
   safely rounded and clipped to int range.  */

static int
scale_image_size (int size, double divisor, double multiplier)
{
  if (divisor != 0)
    {
      double scaled = size * multiplier / divisor;
      if (scaled < INT_MAX)
	{
	  /* Use ceil, as rounding can discard fractional SVG pixels.  */
	  return ceil (scaled);
	}
    }
  return INT_MAX;
}

/* Return a size, in pixels, from the value specified by SYMBOL, which
   may be an integer or a pair of the form (VALUE . 'em) where VALUE
   is a float that is multiplied by the font size to get the final
   dimension.

   If the value doesn't exist in the image spec, or is invalid, return
   -1.
*/
static int
image_get_dimension (struct frame *f, struct image *img, Lisp_Object symbol)
{
  Lisp_Object value = image_spec_value (img->spec, symbol, NULL);

  if (FIXNATP (value))
    {
      /* On a terminal a pixel is a character cell.  */
      int cell_width, cell_height;
      frame_cell_pixel_size (f, &cell_width, &cell_height);
      int cell = (EQ (symbol, QCwidth) || EQ (symbol, QCmax_width)
		  ? cell_width : cell_height);
      return min (XFIXNAT (value), INT_MAX / cell) * cell;
    }
  if (CONSP (value) && NUMBERP (CAR (value)))
    {
      Lisp_Object dim = CDR (value);

      if (EQ (Qem, dim))
        return scale_image_size (img->face_font_size,
                                 1, XFLOATINT (CAR (value)));
      if (EQ (Qch, dim))
        return scale_image_size (img->face_font_height,
                                 1, XFLOATINT (CAR (value)));
      if (EQ (Qcw, dim))
        return scale_image_size (img->face_font_width,
                                 1, XFLOATINT (CAR (value)));
    }
  return -1;
}

/* Calculate the scale of the image.  IMG may be null as it is only
   required when creating an image, and this function is called from
   image cache related functions that do not have access to the image
   structure.  */
static double
image_compute_scale (struct frame *f, Lisp_Object spec, struct image *img)
{
  double scale = 1;
  Lisp_Object value = image_spec_value (spec, QCscale, NULL);

  if (EQ (value, Qdefault))
    {
      Lisp_Object sval = Vimage_scaling_factor;

      /* Compute the scale from factors specified by the value of
	 Vimage_scaling_factor.  */

    invalid_value:
      if (EQ (sval, Qauto))
	{
	  /* This is a tag with which callers of `clear_image_cache' can
	     refer to this image and its likenesses.  */
	  if (img)
	    img->dependencies = Fcons (Qauto, img->dependencies);

	  scale = (FRAME_COLUMN_WIDTH (f) > 10
		   ? (FRAME_COLUMN_WIDTH (f) / 10.0f) : 1);
	}
      else if (NUMBERP (sval))
	scale = XFLOATINT (sval);
      else
	{
	  image_error ("Invalid `image-scaling-factor': %s",
		       Vimage_scaling_factor);

	  /* If Vimage_scaling_factor is set to an invalid value, treat
	     it as though it were the default.  */
	  sval = Qauto;
	  goto invalid_value;
	}
    }
  else if (NUMBERP (value))
    {
      double dval = XFLOATINT (value);
      if (0 <= dval)
	scale = dval;
    }

  if (img)
    img->scale = scale;

  return scale;
}

/* Compute the desired size of an image with native size WIDTH x HEIGHT,
   which is to be displayed on F.  Use IMG to deduce the size.  Store
   the desired size into *D_WIDTH x *D_HEIGHT.  Store -1 x -1 if the
   native size is OK.  */

static void
compute_image_size (struct frame *f, double width, double height,
		    struct image *img,
		    int *d_width, int *d_height)
{
  double scale = image_compute_scale(f, img->spec, img);

  /* If width and/or height is set in the display spec assume we want
     to scale to those values.  If either h or w is unspecified, the
     unspecified should be calculated from the specified to preserve
     aspect ratio.  */
  int desired_width = image_get_dimension (f, img, QCwidth), max_width;
  if (desired_width < 0)
    max_width = image_get_dimension (f, img, QCmax_width);
  else
    {
      desired_width = scale_image_size (desired_width, 1, scale);
      /* :width overrides :max-width. */
      max_width = -1;
    }

  int desired_height = image_get_dimension (f, img, QCheight), max_height;
  if (desired_height < 0)
    max_height = image_get_dimension (f, img, QCmax_height);
  else
    {
      desired_height = scale_image_size (desired_height, 1, scale);
      /* :height overrides :max-height. */
      max_height = -1;
    }

  /* If we have both width/height set explicitly, we skip past all the
     aspect ratio-preserving computations below. */
  if (0 <= desired_width && 0 <= desired_height)
    goto out;

  if (0 <= desired_width)
    /* Width known, calculate height. */
    desired_height = scale_image_size (desired_width, width, height);
  else if (0 <= desired_height)
    /* Height known, calculate width. */
    desired_width = scale_image_size (desired_height, height, width);
  else
    {
      desired_width = scale_image_size (width, 1, scale);
      desired_height = scale_image_size (height, 1, scale);
    }

  if (0 <= max_width && max_width < desired_width)
    {
      /* The image is wider than :max-width. */
      desired_width = max_width;
      desired_height = scale_image_size (desired_width, width, height);
    }

  if (0 <= max_height && max_height < desired_height)
    {
      /* The image is higher than :max-height. */
      desired_height = max_height;
      desired_width = scale_image_size (desired_height, height, width);
    }

 out:
  *d_width = desired_width;
  *d_height = desired_height;
}

static void
compute_image_rotation (struct image *img, double *rotation)
{
  bool foundp = false;
  Lisp_Object value = image_spec_value (img->spec, QCrotation, &foundp);
  if (!foundp)
    return;
  if (! NUMBERP (value))
    {
      image_error ("Invalid image `:rotation' parameter");
      return;
    }

  Lisp_Object reduced_angle = Fmod (value, make_fixnum (360));
  if (FLOATP (reduced_angle))
    *rotation = XFLOAT_DATA (reduced_angle);
  else
    *rotation = XFIXNUM (reduced_angle);
}

/* Return a copy of pixel buffer PIMG rotated clockwise by TURNS
   quarter turns and then, if FLIP, mirrored horizontally.  Free
   PIMG.  */

static Emacs_Pix_Container
image_rotate_pix_container (Emacs_Pix_Container pimg, int turns, bool flip)
{
  if (!pimg || !pimg->data)
    return pimg;

  int w = pimg->width, h = pimg->height;
  int new_w = turns % 2 ? h : w, new_h = turns % 2 ? w : h;
  Emacs_Pix_Container dst
    = image_create_pix_container (new_w, new_h,
				  pimg->bits_per_pixel == 8 ? 1 : 32);

  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      {
	int dx, dy;
	switch (turns)
	  {
	  case 1: dx = h - 1 - y; dy = x; break;
	  case 2: dx = w - 1 - x; dy = h - 1 - y; break;
	  case 3: dx = y; dy = w - 1 - x; break;
	  default: dx = x; dy = y; break;
	  }
	if (flip)
	  dx = new_w - 1 - dx;
	PUT_PIXEL (dst, dx, dy, GET_PIXEL (pimg, x, y));
      }

  image_free_pix_container (pimg);
  return dst;
}

/* Compute the display size of IMG on frame F and apply the rotation
   and flipping requested by its specification.  The terminal scales
   images itself when displaying them, so the pixels are left at their
   original size and only IMG->width and IMG->height change.  */

static void
image_set_transform (struct frame *f, struct image *img)
{
  int width, height;
  compute_image_size (f, img->width, img->height, img, &width, &height);
  img->width = width;
  img->height = height;

  double rotation = 0.0;
  compute_image_rotation (img, &rotation);
  bool flip = !NILP (image_spec_value (img->spec, QCflip, NULL));

  int turns = (rotation == 0 ? 0 : rotation == 90 ? 1
	       : rotation == 180 ? 2 : rotation == 270 ? 3 : -1);
  if (turns < 0)
    {
      image_error ("No native support for rotation by %g degrees",
		   make_float (rotation));
      return;
    }

  if (turns == 0 && !flip)
    return;

  img->pixmap = image_rotate_pix_container (img->pixmap, turns, flip);
  img->mask = image_rotate_pix_container (img->mask, turns, flip);
  xfree (img->rgba);
  img->rgba = NULL;
  if (turns % 2)
    {
      img->width = height;
      img->height = width;
    }
}

/* Return the id of image with Lisp specification SPEC on frame F.
   SPEC must be a valid Lisp image specification (see valid_image_p).  */

ptrdiff_t
lookup_image (struct frame *f, Lisp_Object spec, int face_id)
{
  struct image *img;
  EMACS_UINT hash;

  if (FRAME_FACE_CACHE (f) == NULL)
    init_frame_faces (f);
  if (FRAME_FACE_CACHE (f)->used == 0)
    recompute_basic_faces (f);
  if (face_id < 0 || face_id >= FRAME_FACE_CACHE (f)->used)
    face_id = DEFAULT_FACE_ID;

  struct face *face = FACE_FROM_ID (f, face_id);
  unsigned long foreground = image_face_color (f, face->foreground, false);
  unsigned long background = image_face_color (f, face->background, true);
  /* Terminal faces have no font; their metrics are those of a
     character cell.  */
  int cell_width, cell_height;
  frame_cell_pixel_size (f, &cell_width, &cell_height);
  int font_size = face->font ? face->font->pixel_size : cell_height;
  char *font_family = SSDATA (face->lface[LFACE_FAMILY_INDEX]);

  /* F must be a terminal frame, and SPEC must be a valid image
     specification.  */
  eassert (FRAME_TERMCAP_P (f));
  eassert (valid_image_p (spec));

  /* Look up SPEC in the hash table of the image cache.  */
  hash = sxhash (filter_image_spec (spec));
  img = search_image_cache (f, spec, hash, foreground, background,
			    font_size, font_family, false);
  if (img && img->load_failed_p)
    {
      free_image (f, img);
      img = NULL;
    }

  /* If not found, create a new image and cache it.  */
  if (img == NULL)
    {
      block_input ();
      img = make_image (spec, hash);
      cache_image (f, img);
      img->face_foreground = foreground;
      img->face_background = background;
      img->face_font_size = font_size;
      img->face_font_height = face->font ? face->font->height : cell_height;
      img->face_font_width = (face->font ? face->font->average_width
			      : cell_width);
      ptrdiff_t len = strlen (font_family) + 1;
      img->face_font_family = xmalloc (len);
      memcpy (img->face_font_family, font_family, len);
      img->load_failed_p = ! img->type->load_img (f, img);

      /* If we can't load the image, and we don't have a width and
	 height, use some arbitrary width and height so that we can
	 draw a rectangle for it.  */
      if (img->load_failed_p)
	{
	  Lisp_Object value;

	  value = image_spec_value (spec, QCwidth, NULL);
	  img->width = (FIXNUMP (value)
			? XFIXNAT (value) : DEFAULT_IMAGE_WIDTH);
	  value = image_spec_value (spec, QCheight, NULL);
	  img->height = (FIXNUMP (value)
			 ? XFIXNAT (value) : DEFAULT_IMAGE_HEIGHT);
	}
      else
	{
	  /* Handle image type independent image attributes
	     `:ascent ASCENT', `:margin MARGIN', `:relief RELIEF',
	     `:background COLOR'.  */
	  Lisp_Object ascent, margin, relief, bg;
	  int relief_bound;

	  ascent = image_spec_value (spec, QCascent, NULL);
	  if (FIXNUMP (ascent))
	    img->ascent = XFIXNUM (ascent);
	  else if (EQ (ascent, Qcenter))
	    img->ascent = CENTERED_IMAGE_ASCENT;

	  margin = image_spec_value (spec, QCmargin, NULL);
	  if (FIXNUMP (margin))
	    img->vmargin = img->hmargin = XFIXNUM (margin);
	  else if (CONSP (margin))
	    {
	      img->hmargin = XFIXNUM (XCAR (margin));
	      img->vmargin = XFIXNUM (XCDR (margin));
	    }

	  relief = image_spec_value (spec, QCrelief, NULL);
	  relief_bound = INT_MAX - max (img->hmargin, img->vmargin);
	  if (RANGED_FIXNUMP (- relief_bound, relief, relief_bound))
	    {
	      img->relief = XFIXNUM (relief);
	      img->hmargin += eabs (img->relief);
	      img->vmargin += eabs (img->relief);
	    }

	  if (! img->background_valid)
	    {
	      bg = image_spec_value (img->spec, QCbackground, NULL);
	      if (!NILP (bg))
		{
		  img->background
		    = image_alloc_image_color (f, img, bg, background);
		  img->background_valid = 1;
		}
	    }

	  /* Store the original width and height before transforming the image.  */
	  img->original_width = img->width;
	  img->original_height = img->height;

	  /* Do image transformations and compute masks, unless we
	     don't have the image yet.  */
	  if (!EQ (builtin_lisp_symbol (img->type->type), Qpostscript))
	    postprocess_image (f, img);

          /* postprocess_image above may modify the image or the mask,
             relying on the image's real width and height, so
             image_set_transform must be called after it.  */
          image_set_transform (f, img);
	}

      unblock_input ();
    }

  /* IMG is now being used, so set its timestamp to the current
     time.  */
  img->timestamp = current_timespec ();

  /* Value is the image id.  */
  return img->id;
}


/* Cache image IMG in the image cache of frame F.  */

static void
cache_image (struct frame *f, struct image *img)
{
  struct image_cache *c = FRAME_IMAGE_CACHE (f);
  ptrdiff_t i;

  if (!c)
    {
      c = FRAME_IMAGE_CACHE (f) = share_image_cache (f);
      c->refcount++;
    }

  /* Find a free slot in c->images.  */
  for (i = 0; i < c->used; ++i)
    if (c->images[i] == NULL)
      break;

  /* If no free slot found, maybe enlarge c->images.  */
  if (i == c->used && c->used == c->size)
    c->images = xpalloc (c->images, &c->size, 1, -1, sizeof *c->images);

  /* Add IMG to c->images, and assign IMG an id.  */
  c->images[i] = img;
  img->id = i;
  if (i == c->used)
    ++c->used;

  /* Add IMG to the cache's hash table.  */
  i = img->hash % IMAGE_CACHE_BUCKETS_SIZE;
  img->next = c->buckets[i];
  if (img->next)
    img->next->prev = img;
  img->prev = NULL;
  c->buckets[i] = img;
}


#if defined (HAVE_WEBP) || defined (HAVE_GIF)

# ifdef HAVE_GIF
struct gif_anim_handle
{
  struct GifFileType *gif;
  unsigned long *pixmap;
};
# endif /* HAVE_GIF */

# ifdef HAVE_WEBP
struct webp_anim_handle
{
  /* Decoder iterator+compositor.  */
  struct WebPAnimDecoder *dec;
  /* Owned copy of input WebP bitstream data consumed by decoder,
     which it must outlive unchanged.  */
  uint8_t *contents;
  /* Timestamp in milliseconds of last decoded frame.  */
  int timestamp;
};
# endif /* HAVE_WEBP */

/* To speed animations up, we keep a cache (based on EQ-ness of the
   image spec/object) where we put the animator iterator.  */

struct anim_cache
{
  /* 'Key' of this cache entry.
     Typically the cdr (plist) of an image spec.  */
  Lisp_Object spec;
  /* Image type dependent animation handle (e.g., WebP iterator), freed
     by 'destructor'.  The union allows maintaining multiple fields per
     image type and image frame without further heap allocations.  */
  union anim_handle
  {
# ifdef HAVE_GIF
    struct gif_anim_handle gif;
# endif /* HAVE_GIF */
# ifdef HAVE_WEBP
    struct webp_anim_handle webp;
# endif /* HAVE_WEBP */
  } handle;
  /* A function to call to free the handle.  */
  void (*destructor) (union anim_handle *);
  /* Current frame index, and total number of frames.  Note that
     different image formats may start at different indices.  */
  int index, frames;
  /* Animation frame dimensions.  */
  int width, height;
  /* This is used to be able to say something about the cache size.
     We don't know how much memory the different libraries actually
     use here (since these cache structures are opaque), so this is
     mostly just the size of the original image file.  */
  intmax_t byte_size;
  /* Last time this cache entry was updated.  */
  struct timespec update_time;
  struct anim_cache *next;
};

static struct anim_cache *anim_cache = NULL;

/* Return a new animation cache entry for image SPEC (which need not be
   an image specification, and is typically its cdr/plist).
   Freed only by pruning the cache.  */
static ATTRIBUTE_MALLOC struct anim_cache *
anim_create_cache (Lisp_Object spec)
{
  struct anim_cache *cache = xzalloc (sizeof *cache);
  cache->spec = spec;
  cache->index = -1;
  cache->frames = -1;
  cache->width = -1;
  cache->height = -1;
  return cache;
}

/* Discard cached images that haven't been used for a minute.  If
   CLEAR is t, remove all animation cache entries.  If CLEAR is
   anything other than nil or t, only remove the entries that have a
   spec `eq' to CLEAR.  */
static void
anim_prune_animation_cache (Lisp_Object clear)
{
  struct anim_cache **pcache = &anim_cache;
  struct timespec old = timespec_sub (current_timespec (),
				      make_timespec (60, 0));

  while (*pcache)
    {
      struct anim_cache *cache = *pcache;
      if (EQ (clear, Qt)
	  || (NILP (clear) && timespec_cmp (old, cache->update_time) > 0)
	  || EQ (clear, cache->spec))
	{
	  if (cache->destructor)
	    cache->destructor (&cache->handle);
	  *pcache = cache->next;
	  xfree (cache);
	}
      else
	pcache = &cache->next;
    }
}

static struct anim_cache *
anim_get_animation_cache (Lisp_Object spec)
{
  struct anim_cache *cache;
  struct anim_cache **pcache = &anim_cache;

  anim_prune_animation_cache (Qnil);

  while (1)
    {
      cache = *pcache;
      if (! cache)
	{
          *pcache = cache = anim_create_cache (spec);
          break;
        }
      if (EQ (spec, cache->spec))
	break;
      pcache = &cache->next;
    }

  cache->update_time = current_timespec ();
  return cache;
}

#endif  /* HAVE_WEBP || HAVE_GIF */

/* Mark Lisp objects in image IMG.  */
static void
mark_image (struct image *img)
{
  mark_object (img->spec);
  mark_object (img->dependencies);

  if (!NILP (img->lisp_data))
    mark_object (img->lisp_data);
  if (!NILP (img->tty_layout))
    mark_object (img->tty_layout);
}

/* Mark every image in image cache C, as well as the global animation
   cache.  */
void
mark_image_cache (struct image_cache *c)
{
  if (c)
    {
      ptrdiff_t i;
      for (i = 0; i < c->used; ++i)
	if (c->images[i])
	  mark_image (c->images[i]);
    }

#if defined HAVE_WEBP || defined HAVE_GIF
  for (struct anim_cache *cache = anim_cache; cache; cache = cache->next)
    mark_object (cache->spec);
#endif
}



/***********************************************************************
			  X / NS / W32 support code
             Most of this code is shared with Android to make
             it easier to maintain.
 ***********************************************************************/

/* Return true if XIMG's size WIDTH x HEIGHT doesn't break the
   windowing system.
   WIDTH and HEIGHT must both be positive.
   If XIMG is null, assume it is a bitmap.  */

static bool
image_check_image_size (Emacs_Pix_Container ximg, int width, int height)
{
  /* FIXME: Implement this check for the HAVE_NS and HAVE_NTGUI cases.
     For now, assume that every image size is allowed on these systems.  */
  return 1;
}

/* Create an Emacs_Pix_Container and a pixmap of size WIDTH x
   HEIGHT for use on frame F.  Set *PIMG and *PIXMAP to the
   Emacs_Pix_Container and Emacs_Pixmap created.  Set (*PIMG)->data
   to a raster of WIDTH x HEIGHT pixels allocated via xmalloc.  Print
   error messages via image_error if an error occurs.  Value is true
   if successful.

   On W32, a DEPTH of zero signifies a 24 bit image, otherwise DEPTH
   should indicate the bit depth of the image.  */

static bool
image_create_x_image_and_pixmap_1 (struct frame *f, int width, int height, int depth,
                                   Emacs_Pix_Container *pimg,
                                   Emacs_Pixmap *pixmap, Picture *picture)
{
  eassert (input_blocked_p ());

  /* Allocate a pixmap of the same size.  */
  *pixmap = image_create_pix_container (width, height, depth);
  if (*pixmap == NO_PIXMAP)
    {
      *pimg = NULL;
      image_error ("Unable to create X pixmap");
      return false;
    }

  *pimg = *pixmap;
  return 1;

}


/* Destroy Emacs_Pix_Container PIMG.  Free data associated with PIMG.  */

static void
image_destroy_x_image (Emacs_Pix_Container pimg)
{
  eassert (input_blocked_p ());
  if (pimg)
    {
      /* On these systems, Emacs_Pix_Containers always point to the same
	 data as pixmaps in `struct image', and therefore must never be
	 freed separately.  */
    }
}


/* Put Emacs_Pix_Container PIMG into pixmap PIXMAP on frame F.
   WIDTH and HEIGHT are width and height of both the image and
   pixmap.  */

static void
gui_put_x_image (struct frame *f, Emacs_Pix_Container pimg,
                 Emacs_Pixmap pixmap, int width, int height)
{
  eassert (pimg == pixmap);
}

/* Thin wrapper for image_create_x_image_and_pixmap_1, so that it matches
   with image_put_x_image.  */

static bool
image_create_x_image_and_pixmap (struct frame *f, struct image *img,
				 int width, int height, int depth,
				 Emacs_Pix_Container *ximg, bool mask_p)
{
  eassert ((!mask_p ? img->pixmap : img->mask) == NO_PIXMAP);

  Picture *picture = NULL;
  return image_create_x_image_and_pixmap_1 (f, width, height, depth, ximg,
                                            !mask_p ? &img->pixmap : &img->mask,
                                            picture);
}

/* Put pixel image PIMG into image IMG on frame F, as a mask if and only
   if MASK_P.  On X, this simply records PIMG on a member of IMG, so
   it can be put into the pixmap afterwards via image_sync_to_pixmaps.
   On the other platforms, it puts PIMG into the pixmap, then frees
   the pixel image and its buffer.  */

static void
image_put_x_image (struct frame *f, struct image *img, Emacs_Pix_Container ximg,
		   bool mask_p)
{
  gui_put_x_image (f, ximg, !mask_p ? img->pixmap : img->mask,
                   img->width, img->height);
  image_destroy_x_image (ximg);
}

/* Get the X image for IMG on frame F.  The resulting X image data
   should be treated as read-only at least on X.  */

static Emacs_Pix_Container
image_get_x_image (struct frame *f, struct image *img, bool mask_p)
{
  return !mask_p ? img->pixmap : img->mask;
}

static void
image_unget_x_image (struct image *img, bool mask_p, Emacs_Pix_Container ximg)
{
}


/***********************************************************************
			      File Handling
 ***********************************************************************/

/* Find image file FILE.  Look in data-directory/images, then
   x-bitmap-file-path.  Value is the full name of the file
   found, or nil if not found.  If PFD is nonnull store into *PFD a
   readable file descriptor for the file, opened in binary mode.  If
   PFD is null, do not open the file.  */

static Lisp_Object
image_find_image_fd (Lisp_Object file, image_fd *pfd)
{
  Lisp_Object file_found, search_path;
  int fd;
  void *platform;

  /* TODO I think this should use something like image-load-path
     instead.  Unfortunately, that can contain non-string elements.  */
  search_path = Fcons (Fexpand_file_name (build_string ("images"),
					  Vdata_directory),
		       Vx_bitmap_file_path);

  /* Try to find FILE in data-directory/images, then x-bitmap-file-path.  */
  platform = NULL;
  fd = openp (search_path, file, Qnil, &file_found,
	      pfd ? Qt : make_fixnum (R_OK), false, false,
	      pfd ? &platform : NULL);
  if (fd == -2)
    {
      /* The file exists locally, but has a file name handler.
	 (This happens, e.g., under Auto Image File Mode.)
	 'openp' didn't open the file, so we should, because the
	 caller expects that.  */
      Lisp_Object encoded_name = ENCODE_FILE (file_found);
      fd = emacs_open (SSDATA (encoded_name), O_RDONLY, 0);
    }
  /* FD is -3 if PLATFORM is set to a valid asset file descriptor on
     Android.  */
  else if (fd < 0 && fd != -3)
    return Qnil;

  if (pfd)
    *pfd = fd;
  return file_found;
}

/* Find image file FILE.  Look in data-directory/images, then
   x-bitmap-file-path.  Value is the full name of the file found, or
   nil if not found.  */

Lisp_Object
image_find_image_file (Lisp_Object file)
{
  return image_find_image_fd (file, 0);
}

/* Read FILE into memory.  Value is a pointer to a buffer allocated
   with xmalloc holding FILE's contents.  Value is null if an error
   occurred.  FD is a file descriptor open for reading FILE.  Set
   *SIZE to the size of the file.  */

static char *
slurp_file (image_fd fd, ptrdiff_t *size)
{
  FILE *fp = emacs_fdopen (fd, "rb");

  char *buf = NULL;
  struct stat st;

  if (fp)
    {
      specpdl_ref count = SPECPDL_INDEX ();
      record_unwind_protect_ptr (fclose_unwind, fp);

      if (sys_fstat (fileno (fp), &st) == 0
	  && 0 <= st.st_size && st.st_size < min (PTRDIFF_MAX, SIZE_MAX))
	{
	  /* Report an error if we read past the purported EOF.
	     This can happen if the file grows as we read it.  */
	  ptrdiff_t buflen = st.st_size;
	  buf = xmalloc (buflen + 1);
	  if (fread (buf, 1, buflen + 1, fp) == buflen)
	    *size = buflen;
	  else
	    {
	      xfree (buf);
	      buf = NULL;
	    }
	}

      unbind_to (count, Qnil);
    }

  return buf;
}

/* Like slurp_file above, but with added error handling.  Value is
   null if an error occurred.  Set SIZE to the size of the file.
   IMAGE_TYPE describes the image type (e.g. "PNG").  */

static char *
slurp_image (Lisp_Object filename, ptrdiff_t *size, const char *image_type)
{
  image_fd fd;
  Lisp_Object file = image_find_image_fd (filename, &fd);
  if (!STRINGP (file))
    {
      image_not_found_error (filename);
      return NULL;
    }
  char *result = slurp_file (fd, size);
  if (result == NULL)
    image_error ("Error loading %s image `%s'",
		 build_unibyte_string (image_type),
		 file);
  return result;
}


/***********************************************************************
			      XBM images
 ***********************************************************************/

static bool xbm_file_p (Lisp_Object);


/* Indices of image specification fields in xbm_format, below.  */

enum xbm_keyword_index
{
  XBM_TYPE,
  XBM_FILE,
  XBM_WIDTH,
  XBM_HEIGHT,
  XBM_STRIDE,
  XBM_DATA,
  XBM_FOREGROUND,
  XBM_BACKGROUND,
  XBM_ASCENT,
  XBM_MARGIN,
  XBM_RELIEF,
  XBM_ALGORITHM,
  XBM_HEURISTIC_MASK,
  XBM_MASK,
  XBM_DATA_WIDTH,
  XBM_DATA_HEIGHT,
  XBM_LAST
};

/* Vector of image_keyword structures describing the format
   of valid XBM image specifications.  */

static const struct image_keyword xbm_format[XBM_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":width",		IMAGE_POSITIVE_INTEGER_VALUE,		0},
  {":height",		IMAGE_POSITIVE_INTEGER_VALUE,		0},
  {":stride",		IMAGE_POSITIVE_INTEGER_VALUE,		0},
  {":data",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":foreground",	IMAGE_STRING_OR_NIL_VALUE,		0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversion",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":data-width",	IMAGE_POSITIVE_INTEGER_VALUE,		0},
  {":data-height",	IMAGE_POSITIVE_INTEGER_VALUE,		0}
};

/* Tokens returned from xbm_scan.  */

enum xbm_token
{
  XBM_TK_IDENT = 256,
  XBM_TK_NUMBER,
  XBM_TK_OVERFLOW
};


/* Return true if OBJECT is a valid XBM-type image specification.
   A valid specification is a list starting with the symbol `image'.
   The rest of the list is a property list which must contain an
   entry `:type xbm'.

   If the specification specifies a file to load, it must contain
   an entry `:file FILENAME' where FILENAME is a string.

   If the specification is for a bitmap loaded from memory it must
   contain `:data-width WIDTH', `:data-height HEIGHT', and `:data DATA',
   where WIDTH and HEIGHT are integers > 0.  DATA may be:

   1. a string large enough to hold the bitmap data, i.e. it must
   have a size >= (WIDTH + 7) / 8 * HEIGHT

   2. a bool-vector of size >= WIDTH * HEIGHT

   3. a vector of strings or bool-vectors, one for each line of the
   bitmap.

   4. a string containing an in-memory XBM file.

   Both the file and data forms may contain the additional entries
   `:background COLOR' and `:foreground COLOR'.  If not present,
   the foreground and background of the frame on which the image is
   displayed are used.  */

static bool
xbm_image_p (Lisp_Object object)
{
  struct image_keyword kw[XBM_LAST];

  memcpy (kw, xbm_format, sizeof kw);
  if (!parse_image_spec (object, kw, XBM_LAST, Qxbm))
    return 0;

  eassert (EQ (kw[XBM_TYPE].value, Qxbm));

  if (kw[XBM_FILE].count)
    {
      if (kw[XBM_DATA].count)
	return 0;
    }
  else if (! (kw[XBM_DATA].count && xbm_file_p (kw[XBM_DATA].value)))
    /* Not an in-memory XBM file.  */
    {
      Lisp_Object data;
      int width, height, stride;

      /* Entries for `:data-width', `:data-height', and `:data' must be
	 present.  */
      if (!kw[XBM_DATA_WIDTH].count
	  || !kw[XBM_DATA_HEIGHT].count
	  || !kw[XBM_DATA].count)
	return 0;

      data = kw[XBM_DATA].value;
      width = XFIXNAT (kw[XBM_DATA_WIDTH].value);
      height = XFIXNAT (kw[XBM_DATA_HEIGHT].value);

      if (!kw[XBM_STRIDE].count)
	stride = width;
      else
	stride = XFIXNAT (kw[XBM_STRIDE].value);

      /* Check type of data, and width and height against contents of
	 data.  */
      if (VECTORP (data))
	{
	  EMACS_INT i;

	  /* Number of elements of the vector must be >= height.  */
	  if (ASIZE (data) < height)
	    return 0;

	  /* Each string or bool-vector in data must be large enough
	     for one line of the image.  */
	  for (i = 0; i < height; ++i)
	    {
	      Lisp_Object elt = AREF (data, i);

	      if (STRINGP (elt))
		{
		  if (SCHARS (elt) < stride / CHAR_BIT)
		    return 0;
		}
	      else if (BOOL_VECTOR_P (elt))
		{
		  if (bool_vector_size (elt) < width)
		    return 0;
		}
	      else
		return 0;
	    }
	}
      else if (STRINGP (data))
	{
	  if (SCHARS (data) < stride / CHAR_BIT * height)
	    return 0;
	}
      else if (BOOL_VECTOR_P (data))
	{
	  if (height > 1 && stride != (width + CHAR_BIT - 1)
	      / CHAR_BIT * CHAR_BIT)
	    return 0;

	  if (bool_vector_size (data) / height < stride)
	    return 0;
	}
      else
	return 0;
    }

  return 1;
}


/* Scan a bitmap file.  FP is the stream to read from.  Value is
   either an enumerator from enum xbm_token, or a character for a
   single-character token, or 0 at end of file.  If scanning an
   identifier, store the lexeme of the identifier in SVAL.  If
   scanning a number, store its value in *IVAL.  */

static int
xbm_scan (char **s, char *end, char *sval, int *ival)
{
  unsigned char c UNINIT;
  char *sval_end = sval + BUFSIZ;

 loop:

  /* Skip white space.  */
  while (*s < end && (c = *(*s)++, c_isspace (c)))
    ;

  if (*s >= end)
    c = 0;
  else if (c_isdigit (c))
    {
      int value = 0, digit;
      bool overflow = false;

      if (c == '0' && *s < end)
	{
	  c = *(*s)++;
	  if (c == 'x' || c == 'X')
	    {
	      while (*s < end)
		{
		  c = *(*s)++;
		  digit = char_hexdigit (c);
		  if (digit < 0)
		    break;
		  overflow |= ckd_mul (&value, value, 16);
		  value += digit;
		}
	    }
	  else if ('0' <= c && c <= '7')
	    {
	      value = c - '0';
	      while (*s < end
		     && (c = *(*s)++, '0' <= c && c <= '7'))
		{
		  overflow |= ckd_mul (&value, value, 8);
		  value += c - '0';
		}
	    }
	}
      else
	{
	  value = c - '0';
	  while (*s < end
		 && (c = *(*s)++, c_isdigit (c)))
	    {
	      overflow |= ckd_mul (&value, value, 10);
	      overflow |= ckd_add (&value, value, c - '0');
	    }
	}

      if (*s < end)
	*s = *s - 1;
      *ival = value;
      return overflow ? XBM_TK_OVERFLOW : XBM_TK_NUMBER;
    }
  /* Character literal.  XBM images typically contain hex escape
     sequences and not actual characters, so we only try to handle
     that here.  */
  else if (c == '\'')
    {
      int value = 0, digit;
      bool overflow = false;

      if (*s == end)
	return 0;

      c = *(*s)++;

      if (c != '\\' || *s == end)
	return 0;

      c = *(*s)++;

      if (c == 'x')
	{
	  while (*s < end)
	    {
	      c = *(*s)++;

	      if (c == '\'')
		{
		  *ival = value;
		  return overflow ? XBM_TK_OVERFLOW : XBM_TK_NUMBER;
		}

	      digit = char_hexdigit (c);

	      if (digit < 0)
		return 0;

	      overflow |= ckd_mul (&value, value, 16);
	      value += digit;
	    }
	}

      return 0;
    }
  else if (c_isalpha (c) || c == '_')
    {
      *sval++ = c;
      while (*s < end && sval < sval_end
	     && (c = *(*s)++, (c_isalnum (c) || c == '_')))
	*sval++ = c;
      *sval = 0;
      if (*s < end)
	*s = *s - 1;
      return XBM_TK_IDENT;
    }
  else if (c == '/' && **s == '*')
    {
      /* C-style comment.  */
      ++*s;
      while (**s && (**s != '*' || *(*s + 1) != '/'))
	++*s;
      if (**s)
	{
	  *s += 2;
	  goto loop;
	}
    }

  return c;
}

static void
Create_Pixmap_From_Bitmap_Data (struct frame *f, struct image *img, char *data,
				RGB_PIXEL_COLOR fg, RGB_PIXEL_COLOR bg,
				bool non_default_colors)
{
  Emacs_Color fgbg[] = {{.pixel = fg}, {.pixel = bg}};
  image_query_colors (f, fgbg, countof (fgbg));
  fg = lookup_rgb_color (f, fgbg[0].red, fgbg[0].green, fgbg[0].blue);
  bg = lookup_rgb_color (f, fgbg[1].red, fgbg[1].green, fgbg[1].blue);
  img->pixmap
    = image_pix_container_create_from_bitmap_data (data, img->width,
						   img->height, fg, bg);
}



/* Replacement for XReadBitmapFileData which isn't available under old
   X versions.  CONTENTS is a pointer to a buffer to parse; END is the
   buffer's end.  Set *WIDTH and *HEIGHT to the width and height of
   the image.  Return in *DATA the bitmap data allocated with xmalloc.
   Value is true if successful.  DATA null means just test if
   CONTENTS looks like an in-memory XBM file.  If INHIBIT_IMAGE_ERROR,
   inhibit the call to image_error when the image size is invalid (the
   bitmap remains unread).  */

static bool
xbm_read_bitmap_data (struct frame *f, char *contents, char *end,
		      int *width, int *height, char **data,
		      bool inhibit_image_error)
{
  char *s = contents;
  char buffer[BUFSIZ];
  bool padding_p = 0;
  bool v10 = 0;
  int bytes_per_line, i, nbytes;
  char *p;
  int value;
  int LA1;

#define match() \
     LA1 = xbm_scan (&s, end, buffer, &value)

#define expect(TOKEN)		\
  do				\
    {				\
      if (LA1 != (TOKEN)) 	\
	goto failure;		\
      match ();			\
    }				\
  while (0)

#define expect_ident(IDENT)					\
     if (LA1 == XBM_TK_IDENT && strcmp (buffer, IDENT) == 0)	\
       match ();						\
     else							\
       goto failure

  *width = *height = -1;
  if (data)
    *data = NULL;
  LA1 = xbm_scan (&s, end, buffer, &value);

  /* Parse defines for width, height and hot-spots.  */
  while (LA1 == '#')
    {
      match ();
      expect_ident ("define");
      expect (XBM_TK_IDENT);

      if (LA1 == XBM_TK_NUMBER)
	{
	  char *q = strrchr (buffer, '_');
	  q = q ? q + 1 : buffer;
	  if (strcmp (q, "width") == 0)
	    *width = value;
	  else if (strcmp (q, "height") == 0)
	    *height = value;
	}
      expect (XBM_TK_NUMBER);
    }

  if (!check_image_size (f, *width, *height))
    {
      if (!inhibit_image_error)
	image_size_error ();
      goto failure;
    }
  else if (data == NULL)
    goto success;

  /* Parse bits.  Must start with `static'.  */
  expect_ident ("static");
  if (LA1 == XBM_TK_IDENT)
    {
      if (strcmp (buffer, "unsigned") == 0)
	{
	  match ();
	  expect_ident ("char");
	}
      else if (strcmp (buffer, "short") == 0)
	{
	  match ();
	  v10 = 1;
	  if (*width % 16 && *width % 16 < 9)
	    padding_p = 1;
	}
      else if (strcmp (buffer, "char") == 0)
	match ();
      else
	goto failure;
    }
  else
    goto failure;

  expect (XBM_TK_IDENT);
  expect ('[');
  expect (']');
  expect ('=');
  expect ('{');

  if (! image_check_image_size (0, *width, *height))
    {
      if (!inhibit_image_error)
	image_error ("Image too large (%dx%d)",
		     make_fixnum (*width), make_fixnum (*height));
      goto failure;
    }
  bytes_per_line = (*width + 7) / 8 + padding_p;
  nbytes = bytes_per_line * *height;
  p = *data = xmalloc (nbytes);

  if (v10)
    {
      for (i = 0; i < nbytes; i += 2)
	{
	  int val = value;
	  expect (XBM_TK_NUMBER);

	  *p++ = XBM_BIT_SHUFFLE (val);
	  if (!padding_p || ((i + 2) % bytes_per_line))
	    *p++ = XBM_BIT_SHUFFLE (value >> 8);

	  if (LA1 == ',' || LA1 == '}')
	    match ();
	  else
	    goto failure;
	}
    }
  else
    {
      for (i = 0; i < nbytes; ++i)
	{
	  int val = value;
	  expect (XBM_TK_NUMBER);

	  *p++ = XBM_BIT_SHUFFLE (val);

	  if (LA1 == ',' || LA1 == '}')
	    match ();
	  else
	    goto failure;
	}
    }

 success:
  return 1;

 failure:

  if (data && *data)
    {
      xfree (*data);
      *data = NULL;
    }
  return 0;

#undef match
#undef expect
#undef expect_ident
}


/* Load XBM image IMG which will be displayed on frame F from buffer
   CONTENTS.  END is the end of the buffer.  Value is true if
   successful.  */

static bool
xbm_load_image (struct frame *f, struct image *img, char *contents, char *end)
{
  bool rc;
  char *data;
  bool success_p = 0;

  rc = xbm_read_bitmap_data (f, contents, end, &img->width, &img->height,
			     &data, 0);

  if (rc)
    {
      unsigned long foreground = img->face_foreground;
      unsigned long background = img->face_background;
      bool non_default_colors = 0;
      Lisp_Object value;

      eassert (img->width > 0 && img->height > 0);

      /* Get foreground and background colors, maybe allocate colors.  */
      value = image_spec_value (img->spec, QCforeground, NULL);
      if (!NILP (value))
	{
	  foreground = image_alloc_image_color (f, img, value, foreground);
	  non_default_colors = 1;
	}
      value = image_spec_value (img->spec, QCbackground, NULL);
      if (!NILP (value))
	{
	  background = image_alloc_image_color (f, img, value, background);
	  img->background = background;
	  img->background_valid = 1;
	  non_default_colors = 1;
	}

      if (image_check_image_size (0, img->width, img->height))
	Create_Pixmap_From_Bitmap_Data (f, img, data,
					foreground, background,
					non_default_colors);
      else
	img->pixmap = NO_PIXMAP;
      xfree (data);

      if (img->pixmap == NO_PIXMAP)
	{
	  image_clear_image (f, img);
	  image_error ("Unable to create X pixmap for `%s'", img->spec);
	}
      else
	success_p = 1;
    }
  else
    image_error ("Error loading XBM image `%s'", img->spec);

  return success_p;
}


/* Value is true if DATA looks like an in-memory XBM file.  */

static bool
xbm_file_p (Lisp_Object data)
{
  int w, h;
  return (STRINGP (data)
	  && xbm_read_bitmap_data (NULL, SSDATA (data),
				   SSDATA (data) + SBYTES (data),
				   &w, &h, NULL, 1));
}


/* Fill image IMG which is used on frame F with pixmap data.  Value is
   true if successful.  */

static bool
xbm_load (struct frame *f, struct image *img)
{
  bool success_p = 0;
  Lisp_Object file_name;

  eassert (xbm_image_p (img->spec));

  /* If IMG->spec specifies a file name, create a non-file spec from it.  */
  file_name = image_spec_value (img->spec, QCfile, NULL);
  if (STRINGP (file_name))
    {
      ptrdiff_t size;
      char *contents = slurp_image (file_name, &size, "XBM");
      if (contents == NULL)
	return false;
      success_p = xbm_load_image (f, img, contents, contents + size);
      xfree (contents);
    }
  else
    {
      struct image_keyword fmt[XBM_LAST];
      Lisp_Object data;
      unsigned long foreground = img->face_foreground;
      unsigned long background = img->face_background;
      bool non_default_colors = 0;
      char *bits;
      bool parsed_p;
      bool in_memory_file_p = 0;

      /* See if data looks like an in-memory XBM file.  */
      data = image_spec_value (img->spec, QCdata, NULL);
      in_memory_file_p = xbm_file_p (data);

      /* Parse the image specification.  */
      memcpy (fmt, xbm_format, sizeof fmt);
      parsed_p = parse_image_spec (img->spec, fmt, XBM_LAST, Qxbm);
      eassert (parsed_p);

      /* Get specified width, and height.  */
      if (!in_memory_file_p)
	{
	  img->width = XFIXNAT (fmt[XBM_DATA_WIDTH].value);
	  img->height = XFIXNAT (fmt[XBM_DATA_HEIGHT].value);
	  eassert (img->width > 0 && img->height > 0);
	  if (!check_image_size (f, img->width, img->height))
	    {
	      image_size_error ();
	      return 0;
	    }
	}

      /* Get foreground and background colors, maybe allocate colors.  */
      if (fmt[XBM_FOREGROUND].count
	  && STRINGP (fmt[XBM_FOREGROUND].value))
	{
	  foreground = image_alloc_image_color (f,
                                                img,
                                                fmt[XBM_FOREGROUND].value,
                                                foreground);
	  non_default_colors = 1;
	}

      if (fmt[XBM_BACKGROUND].count
	  && STRINGP (fmt[XBM_BACKGROUND].value))
	{
	  background = image_alloc_image_color (f,
                                                img,
                                                fmt[XBM_BACKGROUND].value,
                                                background);
	  non_default_colors = 1;
	}

      if (in_memory_file_p)
	success_p = xbm_load_image (f, img, SSDATA (data),
				    SSDATA (data) + SBYTES (data));
      else
	{
	  USE_SAFE_ALLOCA;

	  if (VECTORP (data))
	    {
	      int i;
	      char *p;
	      int nbytes = (img->width + CHAR_BIT - 1) / CHAR_BIT;

	      SAFE_NALLOCA (bits, nbytes, img->height);
	      p = bits;
	      for (i = 0; i < img->height; ++i, p += nbytes)
		{
		  Lisp_Object line = AREF (data, i);
		  if (STRINGP (line))
		    memcpy (p, SDATA (line), nbytes);
		  else
		    memcpy (p, bool_vector_data (line), nbytes);
		}
	    }
	  else if (STRINGP (data))
	    bits = SSDATA (data);
	  else
	    bits = (char *) bool_vector_data (data);

	  /* Create the pixmap.  */

	  if (image_check_image_size (0, img->width, img->height))
	    Create_Pixmap_From_Bitmap_Data (f, img, bits,
					    foreground, background,
					    non_default_colors);
	  else
	    img->pixmap = NO_PIXMAP;

	  if (img->pixmap)
	    success_p = 1;
	  else
	    {
	      image_error ("Unable to create pixmap for XBM image `%s'",
			   img->spec);
	      image_clear_image (f, img);
	    }

	  SAFE_FREE ();
	}
    }

  return success_p;
}

/***********************************************************************
			      Canvas
 ***********************************************************************/

/* Indices of image specification fields in canvas_format, below.  */

enum canvas_keyword_index
{
  CANVAS_TYPE,
  CANVAS_ID,
  CANVAS_FILE,
  CANVAS_DATA,
  CANVAS_WIDTH,
  CANVAS_HEIGHT,
  CANVAS_ASCENT,
  CANVAS_MARGIN,
  CANVAS_RELIEF,
  CANVAS_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword canvas_format[CANVAS_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":id",		IMAGE_SYMBOL_VALUE,			1},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":data",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":data-width",	IMAGE_POSITIVE_INTEGER_VALUE,		1},
  {":data-height",	IMAGE_POSITIVE_INTEGER_VALUE,		1},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
};

/* Weak hash map associating canvas image specs with the canvas objects.

   As long as a canvas image spec object is alive, the canvas object
   backing it, will stay alive.  As soon as the GC runs and frees
   unreferenced canvas image specs, the specs are are also removed from
   the weak canvas_map.  Then canvas_free_unused will check the
   canvas_map and free the backing canvas objects.   */

static Lisp_Object canvas_map;

/* Linked list of all canvas objects.  */

static struct canvas* canvas_list = 0;

/* Parse canvas specification OBJECT and return true if valid.  */

static bool
canvas_parse (Lisp_Object object, struct image_keyword *fmt)
{
  memcpy (fmt, canvas_format, sizeof canvas_format);

  /* Check that only one of :data or :file is present.  */
  if (!parse_image_spec (object, fmt, CANVAS_LAST, Qcanvas)
      || fmt[CANVAS_FILE].count + fmt[CANVAS_DATA].count > 1)
    return false;

  ptrdiff_t w = XFIXNAT (fmt[CANVAS_WIDTH].value);
  ptrdiff_t h = XFIXNAT (fmt[CANVAS_HEIGHT].value);

  /* Check that w*h*4 does not overflow */
  return w <= INT_MAX / 4 / h;
}

/* Return true if OBJECT is a valid canvas image specification.  */

static bool
canvas_image_p (Lisp_Object object)
{
  struct image_keyword fmt[CANVAS_LAST];
  return canvas_parse (object, fmt);
}

/* Clear canvas list.  All canvases which are not referenced anymore in
   the weak hash table canvas_map are freed.  */

static void
canvas_free_unused (void)
{
  /* Mark all referenced canvases as used (negative width).  */
  DOHASH (XHASH_TABLE (canvas_map), k, v)
    ((struct canvas *)XFIXNUMPTR (v))->width *= -1;

  /* Free unreferenced canvases and remove them from the list.  */
  struct canvas **p = &canvas_list;
  while (*p)
    {
      struct canvas *c = *p;
      if (c->width < 0)
        {
	  p = &c->next;
	  c->width *= -1;
	}
      else
	{
	  *p = c->next;
	  xfree (c->data);
	  xfree (c);
        }
    }
}

/* Copy pixel data into canvas C from a parsed image keyword array FMT.

   :data must be an unibyte string of exactly 4*WIDTH*HEIGHT bytes, or a
   vector of size WIDTH*HEIGHT in row-major order, where each element is
   a 32 bit integer.  :file names a binary file with size 4*WIDTH*HEIGHT
   bytes.  */

static void
canvas_apply_data (struct canvas *c, struct image_keyword *fmt)
{
  ptrdiff_t expected_size = (ptrdiff_t) {c->width} * c->height;

  Lisp_Object data = fmt[CANVAS_DATA].value;
  Lisp_Object file = fmt[CANVAS_FILE].value;

  if (STRINGP (data)) /* Unibyte string data in ARGB32 format.  */
    {
      if (STRING_MULTIBYTE (data))
	{
          image_error ("Canvas :data string must be unibyte");
	  return;
	}

      if (SBYTES (data) != 4 * expected_size)
	{
          image_error ("Canvas :data size mismatch");
	  return;
	}

      const uint32_t *buf = (const uint32_t *) SDATA (data);
#ifdef WORDS_BIGENDIAN
      for (ptrdiff_t i = 0; i < expected_size; ++i)
	c->data[i] = bswap_32 (buf[i]);
#else
      for (ptrdiff_t i = 0; i < expected_size; ++i)
	c->data[i] = buf[i];
#endif
    }
  else if (VECTORP (data)) /* Vector of ARGB32 integers.  */
    {
      if (ASIZE (data) != expected_size)
	{
	  image_error ("Canvas :data size mismatch");
	  return;
	}

      for (ptrdiff_t i = 0; i < expected_size; ++i)
	{
          Lisp_Object pixel = AREF (data, i);
	  uint32_t pix;
	  intmax_t bigpix;
	  if (FIXNUMP (pixel)
	      ? ckd_add (&pix, XFIXNUM (pixel), 0)
	      : (UINT32_MAX <= MOST_POSITIVE_FIXNUM || !BIGNUMP (pixel)
		 || ! (bigpix = bignum_to_intmax (pixel))
		 || ckd_add (&pix, bigpix, 0)))
	    {
	      image_error ("Expected 0 <= datum < 2**32 "
			   "in the canvas :data vector");
	      return;
	    }
	  c->data[i] = pix;
	}
    }
  else if (STRINGP (file)) /* Binary file with ARGB32 data.  */
    {
      image_fd fd;
      Lisp_Object found = image_find_image_fd (file, &fd);
      if (!STRINGP (found))
	{
	  image_error ("Cannot open image :file for canvas %s", file);
	  return;
	}

      ptrdiff_t nbytes;
      uint32_t *buf = (uint32_t *) slurp_file (fd, &nbytes);
      if (!buf)
	{
	  image_error ("Cannot read image :file for canvas %s", file);
	  return;
	}

      if (nbytes != 4 * expected_size)
	{
	  image_error ("Canvas :file size mismatch for %s", file);
	  xfree (buf);
	  return;
	}

#ifdef WORDS_BIGENDIAN
      for (ptrdiff_t i = 0; i < expected_size; ++i)
	c->data[i] = bswap_32 (buf[i]);
#else
      for (ptrdiff_t i = 0; i < expected_size; ++i)
	c->data[i] = buf[i];
#endif

      xfree (buf);
    }
}

/* Get canvas object for IMAGE specification.  Returns NULL on error.  */

static struct canvas*
canvas_get (Lisp_Object image, struct image_keyword *fmt)
{
  if (!canvas_parse (image, fmt))
    {
      image_error ("Not a canvas image specification");
      return NULL;
    }

  Lisp_Object canvas_ptr = Fgethash (image, canvas_map, Qnil);
  struct canvas* c = NILP (canvas_ptr) ? 0 : XFIXNUMPTR (canvas_ptr);
  int width = XFIXNAT (fmt[CANVAS_WIDTH].value),
      height = XFIXNAT (fmt[CANVAS_HEIGHT].value);

  if (!c)
    {
      /* Free old canvases now, when allocating a new one, to keep
         memory usage low.  */
      canvas_free_unused ();

      c = xzalloc (sizeof (struct canvas));
      c->refresh = 2; /* 2 in order to enforce first refresh.  */
      c->width = width;
      c->height = height;
      c->data = xzalloc (4 * width * height);

      /* Register the canvas in the list and the map.  */
      c->next = canvas_list;
      canvas_list = c;
      Fputhash (image, make_pointer_integer (c), canvas_map);

      /* Initialize pixel buffer from :data or :file if supplied.  */
      canvas_apply_data (c, fmt);
    }
  else if (c->width != width || c->height != height)
    {
      /* Resize canvas.  */
      c->width = width;
      c->height = height;
      c->data = xrealloc (c->data, 4 * width * height);
      memset (c->data, 0, 4 * width * height);

      /* Initialize pixel buffer from :data or :file if supplied.  */
      canvas_apply_data (c, fmt);
    }

  return c;
}

/* Create canvas IMG in frame F.  Value is true if successful.  */

static bool
canvas_load (struct frame *f, struct image *img)
{
  struct image_keyword fmt[CANVAS_LAST];
  struct canvas* c = canvas_get (img->spec, fmt);

  if (!c)
    return false;

  img->lisp_data = make_pointer_integer (c);
  img->refresh = 1; /* refresh is always > 0 for canvas images */
  img->width = c->width;
  img->height = c->height;
  img->background_valid = 1;
  img->background_transparent_valid = 1;

  Emacs_Pix_Container ximg;
  if (!image_create_x_image_and_pixmap (f, img, c->width, c->height, 0, &ximg, 0))
    return false;

  image_put_x_image (f, img, ximg, 0);

  return true;
}

/* Prepare image IMG from canvas for display.  */

static void
canvas_prepare_for_display (struct frame *f, struct image *img)
{
  struct canvas *c = XFIXNUMPTR (img->lisp_data);
  img->refresh = c->refresh;
  uint32_t *src = c->data;
  int width = c->width, height = c->height;

  /* If canvas has been resized in the meantime and the image is stale,
     mark frame as garbaged and wait for redisplay.  See also
     uncache_image which handles stale images.  */
  if (width != img->original_width || height != img->original_height)
    {
      SET_FRAME_GARBAGED (f);
      return;
    }

  block_input ();

  /* Copy the premultiplied ARGB32 canvas pixels into the image's
     pixmap and alpha mask.  */
  Emacs_Pix_Container pimg = img->pixmap;
  if (pimg && pimg->data)
    {
      if (!img->mask)
	img->mask = image_create_pix_container (width, height, 1);
      for (int y = 0; y < height; y++)
	for (int x = 0; x < width; x++)
	  {
	    uint32_t argb = src[y * width + x];
	    unsigned int a = argb >> 24;
	    unsigned int r = RED_FROM_ULONG (argb);
	    unsigned int g = GREEN_FROM_ULONG (argb);
	    unsigned int b = BLUE_FROM_ULONG (argb);
	    if (0 < a && a < 0xff)
	      {
		r = min (0xff, (r * 0xff + a / 2) / a);
		g = min (0xff, (g * 0xff + a / 2) / a);
		b = min (0xff, (b * 0xff + a / 2) / a);
	      }
	    PUT_PIXEL (pimg, x, y, RGB_TO_ULONG (r, g, b));
	    PUT_PIXEL (img->mask, x, y, a);
	  }
      xfree (img->rgba);
      img->rgba = NULL;
    }

  unblock_input ();
}

/* Access canvas buffer.  Note that the pixel buffer
 is valid only as long as its dimensions have not been changed.*/

uint32_t *
canvas_data (Lisp_Object image)
{
  struct image_keyword fmt[CANVAS_LAST];
  struct canvas* c = canvas_get (image, fmt);

  if (!c)
    error ("Not a canvas");

  return c->data;
}

DEFUN ("canvas-refresh", Fcanvas_refresh, Scanvas_refresh, 1, 2, 0,
       doc: /* Refresh canvas IMAGE and update it on screen.

If RELOAD-DATA is non-nil, reload the :data or :file from the image
specification before redrawing the canvas.

When `canvas-refresh' is called from a timer or a command, `redisplay'
will be called implicitly after the timer or command.  `redisplay' must
be called explicitly after `canvas-refresh' only when the redraw should
happen from a loop.  See Info node `(elisp) Canvas Images' for
examples.  */)
  (Lisp_Object image, Lisp_Object reload_data)
{
  struct image_keyword fmt[CANVAS_LAST];
  struct canvas* c = canvas_get (image, fmt);

  if (!c)
    error ("Not a canvas");

  /* Reload :data or :file from the image specification.  */
  if (!NILP (reload_data))
    canvas_apply_data (c, fmt);

  /* Increment refresh counter; reset to one on overflow, since the
     refresh counter must always be greater than zero.  */
  if (++c->refresh == 0)
    c->refresh = 1;

  /* Have redisplay show the new contents of the canvas.  */
  block_input ();
  windows_or_buffers_changed = 178;
  /* We do not call `redisplay' or `flush_frame' here.  This means the
     canvas images are not updated immediately on screen, since the
     double buffer won't be flipped immediately.  The next call to
     `redisplay' will flip the double buffer.  */
  unblock_input ();

  return Qnil;
}


/***********************************************************************
			      XPM images
 ***********************************************************************/

static bool xpm_image_p (Lisp_Object object);
static bool xpm_load (struct frame *f, struct image *img);

/* Indices of image specification fields in xpm_format, below.  */

enum xpm_keyword_index
{
  XPM_TYPE,
  XPM_FILE,
  XPM_DATA,
  XPM_ASCENT,
  XPM_MARGIN,
  XPM_RELIEF,
  XPM_ALGORITHM,
  XPM_HEURISTIC_MASK,
  XPM_MASK,
  XPM_COLOR_SYMBOLS,
  XPM_BACKGROUND,
  XPM_LAST
};

/* Vector of image_keyword structures describing the format
   of valid XPM image specifications.  */

static const struct image_keyword xpm_format[XPM_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversion",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":color-symbols",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0}
};

/* Value is true if COLOR_SYMBOLS is a valid color symbols list
   for XPM images.  Such a list must consist of conses whose car and
   cdr are strings.  */

static bool
xpm_valid_color_symbols_p (Lisp_Object color_symbols)
{
  while (CONSP (color_symbols))
    {
      Lisp_Object sym = XCAR (color_symbols);
      if (!CONSP (sym)
	  || !STRINGP (XCAR (sym))
	  || !STRINGP (XCDR (sym)))
	break;
      color_symbols = XCDR (color_symbols);
    }

  return NILP (color_symbols);
}

/* Value is true if OBJECT is a valid XPM image specification.  */

static bool
xpm_image_p (Lisp_Object object)
{
  struct image_keyword fmt[XPM_LAST];
  memcpy (fmt, xpm_format, sizeof fmt);
  return (parse_image_spec (object, fmt, XPM_LAST, Qxpm)
	  /* Either `:file' or `:data' must be present.  */
	  && fmt[XPM_FILE].count + fmt[XPM_DATA].count == 1
	  /* Either no `:color-symbols' or it's a list of conses
	     whose car and cdr are strings.  */
	  && (! fmt[XPM_COLOR_SYMBOLS].count
	      || xpm_valid_color_symbols_p (fmt[XPM_COLOR_SYMBOLS].value)));
}

/* Load image IMG which will be displayed on frame F.  Value is
   true if successful.  */

/* XPM support functions for NS, Haiku and Android where libxpm is not
   available, and for Cairo.  Only XPM version 3 (without any
   extensions) is supported.  */

static void xpm_put_color_table_v (Lisp_Object, const char *,
                                   int, Lisp_Object);
static Lisp_Object xpm_get_color_table_v (Lisp_Object, const char *, int);
static void xpm_put_color_table_h (Lisp_Object, const char *,
                                   int, Lisp_Object);
static Lisp_Object xpm_get_color_table_h (Lisp_Object, const char *, int);

/* Tokens returned from xpm_scan.  */

enum xpm_token
{
  XPM_TK_IDENT = 256,
  XPM_TK_STRING,
  XPM_TK_EOF
};

/* Scan an XPM data and return a character (< 256) or a token defined
   by enum xpm_token above.  *S and END are the start (inclusive) and
   the end (exclusive) addresses of the data, respectively.  Advance
   *S while scanning.  If token is either XPM_TK_IDENT or
   XPM_TK_STRING, *BEG and *LEN are set to the start address and the
   length of the corresponding token, respectively.  */

static int
xpm_scan (const char **s, const char *end, const char **beg, ptrdiff_t *len)
{
  unsigned char c;

  while (*s < end)
    {
      /* Skip white-space.  */
      do
	c = *(*s)++;
      while (c_isspace (c) && *s < end);

      /* gnus-pointer.xpm uses '-' in its identifier.
	 sb-dir-plus.xpm uses '+' in its identifier.  */
      if (c_isalpha (c) || c == '_' || c == '-' || c == '+')
	{
	  *beg = *s - 1;
	  while (*s < end
		 && (c = **s, c_isalnum (c)
		     || c == '_' || c == '-' || c == '+'))
	      ++*s;
	  *len = *s - *beg;
	  return XPM_TK_IDENT;
	}
      else if (c == '"')
	{
	  *beg = *s;
	  while (*s < end && **s != '"')
	    ++*s;
	  *len = *s - *beg;
	  if (*s < end)
	    ++*s;
	  return XPM_TK_STRING;
	}
      else if (c == '/')
	{
	  if (*s < end && **s == '*')
	    {
	      /* C-style comment.  */
	      ++*s;
	      do
		{
		  while (*s < end && *(*s)++ != '*')
		    ;
		}
	      while (*s < end && **s != '/');
	      if (*s < end)
		++*s;
	    }
	  else
	    return c;
	}
      else
	return c;
    }

  return XPM_TK_EOF;
}

/* Functions for color table lookup in XPM data.  A key is a string
   specifying the color of each pixel in XPM data.  A value is either
   an integer that specifies a pixel color, Qt that specifies
   transparency, or Qnil for the unspecified color.  If the length of
   the key string is one, a vector is used as a table.  Otherwise, a
   hash table is used.  */

static Lisp_Object
xpm_make_color_table_v (void (**put_func) (Lisp_Object, const char *, int,
                                           Lisp_Object),
                        Lisp_Object (**get_func) (Lisp_Object, const char *,
                                                  int))
{
  *put_func = xpm_put_color_table_v;
  *get_func = xpm_get_color_table_v;
  return make_nil_vector (256);
}

static void
xpm_put_color_table_v (Lisp_Object color_table,
                       const char *chars_start,
                       int chars_len,
                       Lisp_Object color)
{
  unsigned char uc = *chars_start;
  ASET (color_table, uc, color);
}

static Lisp_Object
xpm_get_color_table_v (Lisp_Object color_table,
                       const char *chars_start,
                       int chars_len)
{
  unsigned char uc = *chars_start;
  return AREF (color_table, uc);
}

static Lisp_Object
xpm_make_color_table_h (void (**put_func) (Lisp_Object, const char *, int,
                                           Lisp_Object),
                        Lisp_Object (**get_func) (Lisp_Object, const char *,
                                                  int))
{
  *put_func = xpm_put_color_table_h;
  *get_func = xpm_get_color_table_h;
  return make_hash_table (&hashtest_equal, DEFAULT_HASH_SIZE, Weak_None);
}

static void
xpm_put_color_table_h (Lisp_Object color_table,
                       const char *chars_start,
                       int chars_len,
                       Lisp_Object color)
{
  struct Lisp_Hash_Table *table = XHASH_TABLE (color_table);
  Lisp_Object chars = make_unibyte_string (chars_start, chars_len);

  hash_hash_t hash_code;
  hash_find_get_hash (table, chars, &hash_code);
  hash_put (table, chars, color, hash_code);
}

static Lisp_Object
xpm_get_color_table_h (Lisp_Object color_table,
                       const char *chars_start,
                       int chars_len)
{
  struct Lisp_Hash_Table *table = XHASH_TABLE (color_table);
  ptrdiff_t i =
    hash_find (table, make_unibyte_string (chars_start, chars_len));

  return i >= 0 ? HASH_VALUE (table, i) : Qnil;
}

enum xpm_color_key {
  XPM_COLOR_KEY_S,
  XPM_COLOR_KEY_M,
  XPM_COLOR_KEY_G4,
  XPM_COLOR_KEY_G,
  XPM_COLOR_KEY_C
};

static const char xpm_color_key_strings[][4] = {"s", "m", "g4", "g", "c"};

static int
xpm_str_to_color_key (const char *s)
{
  for (int i = 0; i < countof (xpm_color_key_strings); i++)
    if (strcmp (xpm_color_key_strings[i], s) == 0)
      return i;
  return -1;
}

static int
xpm_str_to_int (char **buf)
{
  char *p;

  errno = 0;
  long result = strtol (*buf, &p, 10);
  if (errno || p == *buf || result < INT_MIN || result > INT_MAX)
    return -1;

  /* Error out if we see something like "12x3xyz".  */
  if (!c_isspace (*p) && *p != '\0')
    return -1;

  /* Update position to read next integer.  */
  *buf = p;

  return result;
}

static bool
xpm_load_image (struct frame *f,
                struct image *img,
                const char *contents,
                const char *end)
{
  const char *s = contents, *beg, *str;
  char buffer[BUFSIZ];
  int width, height, x, y;
  int num_colors, chars_per_pixel;
  ptrdiff_t len;
  int LA1;
  void (*put_color_table) (Lisp_Object, const char *, int, Lisp_Object);
  Lisp_Object (*get_color_table) (Lisp_Object, const char *, int);
  Lisp_Object color_symbols, color_table;
  int best_key;
  bool have_mask = false;
  Emacs_Pix_Container ximg = NULL, mask_img = NULL;

#define match() \
     LA1 = xpm_scan (&s, end, &beg, &len)

#define expect(TOKEN)		\
  do				\
    {				\
      if (LA1 != (TOKEN)) 	\
	goto failure;		\
      match ();			\
    }				\
  while (0)

#define expect_ident(IDENT)					\
     if (LA1 == XPM_TK_IDENT \
         && strlen (IDENT) == len && memcmp (IDENT, beg, len) == 0)	\
       match ();						\
     else							\
       goto failure

  if (!(end - s >= 9 && memcmp (s, "/* XPM */", 9) == 0))
    goto failure;
  s += 9;
  match ();
  expect_ident ("static");
  expect_ident ("char");
  expect ('*');
  expect (XPM_TK_IDENT);
  expect ('[');
  expect (']');
  expect ('=');
  expect ('{');
  expect (XPM_TK_STRING);
  if (len >= BUFSIZ)
    goto failure;
  memcpy (buffer, beg, len);
  buffer[len] = '\0';
  char *next_int = buffer;
  if ((width = xpm_str_to_int (&next_int)) <= 0)
    goto failure;
  if ((height = xpm_str_to_int (&next_int)) <= 0)
    goto failure;
  if ((num_colors = xpm_str_to_int (&next_int)) <= 0)
    goto failure;
  if ((chars_per_pixel = xpm_str_to_int (&next_int)) <= 0)
    goto failure;

  if (!check_image_size (f, width, height))
    {
      image_size_error ();
      goto failure;
    }

  if (!image_create_x_image_and_pixmap (f, img, width, height, 0, &ximg, 0)
      || !image_create_x_image_and_pixmap (f, img, width, height, 1,
					   &mask_img, 1)
      )
    {
      image_error ("Image too large");
      goto failure;
    }

  expect (',');

  /* Terminals that display images show colors.  */
  best_key = XPM_COLOR_KEY_C;

  color_symbols = image_spec_value (img->spec, QCcolor_symbols, NULL);
  if (chars_per_pixel == 1)
    color_table = xpm_make_color_table_v (&put_color_table,
					  &get_color_table);
  else
    color_table = xpm_make_color_table_h (&put_color_table,
					  &get_color_table);

  while (num_colors-- > 0)
    {
      char *color, *max_color = NULL;
      int key, next_key, max_key = 0;
      Lisp_Object symbol_color = Qnil, color_val;
      Emacs_Color cdef;

      expect (XPM_TK_STRING);
      if (len <= chars_per_pixel || len >= BUFSIZ + chars_per_pixel)
	goto failure;
      memcpy (buffer, beg + chars_per_pixel, len - chars_per_pixel);
      buffer[len - chars_per_pixel] = '\0';

      str = strtok (buffer, " \t");
      if (str == NULL)
	goto failure;
      key = xpm_str_to_color_key (str);
      if (key < 0)
	goto failure;
      do
	{
	  color = strtok (NULL, " \t");
	  if (color == NULL)
	    goto failure;

	  while ((str = strtok (NULL, " \t")) != NULL)
	    {
	      next_key = xpm_str_to_color_key (str);
	      if (next_key >= 0)
		break;
	      color[strlen (color)] = ' ';
	    }

	  if (key == XPM_COLOR_KEY_S)
	    {
	      if (NILP (symbol_color))
		symbol_color = build_string (color);
	    }
	  else if (max_key < key && key <= best_key)
	    {
	      max_key = key;
	      max_color = color;
	    }
	  key = next_key;
	}
      while (str);

      color_val = Qnil;
      if (!NILP (color_symbols) && !NILP (symbol_color))
	{
	  Lisp_Object specified_color = Fassoc (symbol_color, color_symbols, Qnil);

	  if (CONSP (specified_color) && STRINGP (XCDR (specified_color)))
	    {
	      if (xstrcasecmp (SSDATA (XCDR (specified_color)), "None") == 0)
		color_val = Qt;
	      else if (image_defined_color (f, SSDATA (XCDR (specified_color)),
					    &cdef))
		color_val
		  = make_fixnum (lookup_rgb_color (f, cdef.red, cdef.green,
						   cdef.blue));
	    }
	}
      if (NILP (color_val) && max_color)
	{
	  if (xstrcasecmp (max_color, "None") == 0)
	    color_val = Qt;
	  else if (image_defined_color (f, max_color, &cdef))
	    color_val = make_fixnum (lookup_rgb_color (f, cdef.red, cdef.green,
						       cdef.blue));
	}
      if (!NILP (color_val))
	(*put_color_table) (color_table, beg, chars_per_pixel, color_val);

      expect (',');
    }

  unsigned long frame_fg = image_face_color (f, FRAME_FOREGROUND_PIXEL (f),
					     false);
  {
    Emacs_Color color = {.pixel = frame_fg};
    image_query_colors (f, &color, 1);
    frame_fg = lookup_rgb_color (f, color.red, color.green, color.blue);
  }
  for (y = 0; y < height; y++)
    {
      expect (XPM_TK_STRING);
      str = beg;
      if (len < width * chars_per_pixel)
	goto failure;
      for (x = 0; x < width; x++, str += chars_per_pixel)
	{
	  Lisp_Object color_val =
	    (*get_color_table) (color_table, str, chars_per_pixel);

	  PUT_PIXEL (ximg, x, y,
		     FIXNUMP (color_val) ? XFIXNUM (color_val) : frame_fg);
	  PUT_PIXEL (mask_img, x, y,
		     (!EQ (color_val, Qt) ? PIX_MASK_DRAW
		      : (have_mask = true, PIX_MASK_RETAIN)));
	}
      if (y + 1 < height)
	expect (',');
    }

  img->width = width;
  img->height = height;

  /* Maybe fill in the background field while we have ximg handy. */
  if (NILP (image_spec_value (img->spec, QCbackground, NULL)))
    IMAGE_BACKGROUND (img, f, ximg);

  image_put_x_image (f, img, ximg, 0);
  if (have_mask)
    {
      /* Fill in the background_transparent field while we have the
	 mask handy.  */
      image_background_transparent (img, f, mask_img);

      image_put_x_image (f, img, mask_img, 1);
    }
  else
    {
      image_destroy_x_image (mask_img);
      image_clear_image_1 (f, img, CLEAR_IMAGE_MASK);
    }
  return 1;

 failure:
  image_error ("Invalid XPM3 file (%s)", img->spec);
  if (ximg)
    {
      image_destroy_x_image (ximg);
      if (mask_img)
	image_destroy_x_image (mask_img);
      image_clear_image (f, img);
    }
  return 0;

#undef match
#undef expect
#undef expect_ident
}

static bool
xpm_load (struct frame *f,
          struct image *img)
{
  bool success_p = 0;
  Lisp_Object file_name;

  /* If IMG->spec specifies a file name, create a non-file spec from it.  */
  file_name = image_spec_value (img->spec, QCfile, NULL);
  if (STRINGP (file_name))
    {
      ptrdiff_t size;
      char *contents = slurp_image (file_name, &size, "XPM");
      if (contents == NULL)
	return false;

      success_p = xpm_load_image (f, img, contents, contents + size);
      xfree (contents);
    }
  else
    {
      Lisp_Object data;

      data = image_spec_value (img->spec, QCdata, NULL);
      if (!STRINGP (data))
	{
	  image_invalid_data_error (data);
	  return false;
	}
      success_p = xpm_load_image (f, img, SSDATA (data),
				  SSDATA (data) + SBYTES (data));
    }

  return success_p;
}

/***********************************************************************
			     Color table
 ***********************************************************************/

static unsigned long
lookup_rgb_color (struct frame *f, int r, int g, int b)
{
  return RGB_TO_ULONG (r >> 8, g >> 8, b >> 8);
}

static void
init_color_table (void)
{
}


/***********************************************************************
			      Algorithms
 ***********************************************************************/

/* Edge detection matrices for different edge-detection
   strategies.  */

static int emboss_matrix[9] = {
   /* x - 1	x	x + 1  */
        2,     -1,  	  0,		/* y - 1 */
       -1,      0,        1,		/* y     */
        0,      1,       -2		/* y + 1 */
};

static int laplace_matrix[9] = {
   /* x - 1	x	x + 1  */
        1,      0,  	  0,		/* y - 1 */
        0,      0,        0,		/* y     */
        0,      0,       -1		/* y + 1 */
};

/* Value is the intensity of the color whose red/green/blue values
   are R, G, and B.  */

#define COLOR_INTENSITY(R, G, B) ((2 * (R) + 3 * (G) + (B)) / 6)


/* On frame F, return an array of Emacs_Color structures describing image
   IMG->pixmap.  Each Emacs_Color structure has its pixel color set.  RGB_P
   means also fill the red/green/blue members of the Emacs_Color
   structures.  Value is a pointer to the array of Emacs_Color structures,
   allocated with xmalloc; it must be freed by the caller.  */

static Emacs_Color *
image_to_emacs_colors (struct frame *f, struct image *img, bool rgb_p)
{
  int x, y;
  Emacs_Color *colors, *p;
  Emacs_Pix_Context ximg;
  ptrdiff_t nbytes;

  if (ckd_mul (&nbytes, sizeof *colors, img->width)
      || ckd_mul (&nbytes, nbytes, img->height)
      || SIZE_MAX < nbytes)
    memory_full_up ();
  colors = xmalloc (nbytes);

  /* Get the X image or create a memory device context for IMG. */
  ximg = image_get_x_image_or_dc (f, img, 0, &prev);

  /* Fill the `pixel' members of the Emacs_Color array.  I wished there
     were an easy and portable way to circumvent XGetPixel.  */
  p = colors;
  for (y = 0; y < img->height; ++y)
    {
      for (x = 0; x < img->width; ++x, ++p)
	{
	  p->pixel = GET_PIXEL (ximg, x, y);
	  if (rgb_p)
	    {
	      p->red = RED16_FROM_ULONG (p->pixel);
	      p->green = GREEN16_FROM_ULONG (p->pixel);
	      p->blue = BLUE16_FROM_ULONG (p->pixel);
	    }
	}
    }

  image_unget_x_image_or_dc (img, 0, ximg, prev);

  return colors;
}

/* Create IMG->pixmap from an array COLORS of Emacs_Color structures, whose
   RGB members are set.  F is the frame on which this all happens.
   COLORS will be freed; an existing IMG->pixmap will be freed, too.  */

static void
image_from_emacs_colors (struct frame *f, struct image *img, Emacs_Color *colors)
{
  int x, y;
  Emacs_Pix_Container ximage;
  Emacs_Color *p;

  ximage = NULL;

  init_color_table ();

  image_clear_image_1 (f, img, CLEAR_IMAGE_PIXMAP | CLEAR_IMAGE_COLORS);
  image_create_x_image_and_pixmap (f, img, img->width, img->height, 0,
				   &ximage, 0);
  p = colors;
  for (y = 0; y < img->height; ++y)
    for (x = 0; x < img->width; ++x, ++p)
      {
	unsigned long pixel;
	pixel = lookup_rgb_color (f, p->red, p->green, p->blue);
	PUT_PIXEL (ximage, x, y, pixel);
      }

  xfree (colors);

  image_put_x_image (f, img, ximage, false);
}


/* On frame F, perform edge-detection on image IMG.

   MATRIX is a nine-element array specifying the transformation
   matrix.  See emboss_matrix for an example.

   COLOR_ADJUST is a color adjustment added to each pixel of the
   outgoing image.  */

static void
image_detect_edges (struct frame *f, struct image *img,
                    int *matrix, int color_adjust)
{
  Emacs_Color *colors = image_to_emacs_colors (f, img, 1);
  Emacs_Color *new, *p;
  int x, y, i, sum;
  ptrdiff_t nbytes;

  for (i = sum = 0; i < 9; ++i)
    sum += eabs (matrix[i]);

#define COLOR(A, X, Y) ((A) + (Y) * img->width + (X))

  if (ckd_mul (&nbytes, sizeof *new, img->width)
      || ckd_mul (&nbytes, nbytes, img->height))
    memory_full_up ();
  new = xmalloc (nbytes);

  for (y = 0; y < img->height; ++y)
    {
      p = COLOR (new, 0, y);
      p->red = p->green = p->blue = 0xffff/2;
      p = COLOR (new, img->width - 1, y);
      p->red = p->green = p->blue = 0xffff/2;
    }

  for (x = 1; x < img->width - 1; ++x)
    {
      p = COLOR (new, x, 0);
      p->red = p->green = p->blue = 0xffff/2;
      p = COLOR (new, x, img->height - 1);
      p->red = p->green = p->blue = 0xffff/2;
    }

  for (y = 1; y < img->height - 1; ++y)
    {
      p = COLOR (new, 1, y);

      for (x = 1; x < img->width - 1; ++x, ++p)
	{
	  int r, g, b, yy, xx;

	  r = g = b = i = 0;
	  for (yy = y - 1; yy < y + 2; ++yy)
	    for (xx = x - 1; xx < x + 2; ++xx, ++i)
	      if (matrix[i])
	        {
	          Emacs_Color *t = COLOR (colors, xx, yy);
		  r += matrix[i] * t->red;
		  g += matrix[i] * t->green;
		  b += matrix[i] * t->blue;
		}

	  r = (r / sum + color_adjust) & 0xffff;
	  g = (g / sum + color_adjust) & 0xffff;
	  b = (b / sum + color_adjust) & 0xffff;
	  p->red = p->green = p->blue = COLOR_INTENSITY (r, g, b);
	}
    }

  xfree (colors);
  image_from_emacs_colors (f, img, new);

#undef COLOR
}


/* Perform the pre-defined `emboss' edge-detection on image IMG
   on frame F.  */

static void
image_emboss (struct frame *f, struct image *img)
{
  image_detect_edges (f, img, emboss_matrix, 0xffff / 2);
}


/* Transform image IMG which is used on frame F with a Laplace
   edge-detection algorithm.  The result is an image that can be used
   to draw disabled buttons, for example.  */

static void
image_laplace (struct frame *f, struct image *img)
{
  image_detect_edges (f, img, laplace_matrix, 45000);
}


/* Perform edge-detection on image IMG on frame F, with specified
   transformation matrix MATRIX and color-adjustment COLOR_ADJUST.

   MATRIX must be either

   - a list of at least 9 numbers in row-major form
   - a vector of at least 9 numbers

   COLOR_ADJUST nil means use a default; otherwise it must be a
   number.  */

static void
image_edge_detection (struct frame *f, struct image *img,
                      Lisp_Object matrix, Lisp_Object color_adjust)
{
  int i = 0;
  int trans[9];

  if (CONSP (matrix))
    {
      for (i = 0;
	   i < 9 && CONSP (matrix) && NUMBERP (XCAR (matrix));
	   ++i, matrix = XCDR (matrix))
	trans[i] = XFLOATINT (XCAR (matrix));
    }
  else if (VECTORP (matrix) && ASIZE (matrix) >= 9)
    {
      for (i = 0; i < 9 && NUMBERP (AREF (matrix, i)); ++i)
	trans[i] = XFLOATINT (AREF (matrix, i));
    }

  if (NILP (color_adjust))
    color_adjust = make_fixnum (0xffff / 2);

  if (i == 9 && NUMBERP (color_adjust))
    image_detect_edges (f, img, trans, XFLOATINT (color_adjust));
}

static void
image_pixmap_draw_cross (struct frame *f, Emacs_Pixmap pixmap,
			 int x, int y, unsigned int width, unsigned int height,
			 unsigned long color)
{
  /* Draw the two diagonals of the rectangle.  */
  int n = max (width, height);
  for (int i = 0; i < n; i++)
    {
      int dx = n > 1 ? i * (int) (width - 1) / (n - 1) : 0;
      int dy = n > 1 ? i * (int) (height - 1) / (n - 1) : 0;
      if (0 <= x + dx && x + dx < pixmap->width)
	{
	  if (0 <= y + dy && y + dy < pixmap->height)
	    PUT_PIXEL (pixmap, x + dx, y + dy, color);
	  int y2 = y + (int) height - 1 - dy;
	  if (0 <= y2 && y2 < pixmap->height)
	    PUT_PIXEL (pixmap, x + dx, y2, color);
	}
    }
}

/* Transform image IMG on frame F so that it looks disabled.  */

static void
image_disable_image (struct frame *f, struct image *img)
{
  /* Convert to gray, and equalize.  Just drawing such images with a
     stipple can look very odd, so we're using this method instead.  */
  Emacs_Color *colors = image_to_emacs_colors (f, img, 1);
  Emacs_Color *p, *end;
  const int h = 15000;
  const int l = 30000;

  for (p = colors, end = colors + img->width * img->height;
       p < end;
       ++p)
    {
      int i = COLOR_INTENSITY (p->red, p->green, p->blue);
      int i2 = (0xffff - h - l) * i / 0xffff + l;
      p->red = p->green = p->blue = i2;
    }

  image_from_emacs_colors (f, img, colors);

  /* Draw a cross over the disabled image, if we should.  */
  if (cross_disabled_images)
    {

#define CrossForeground(f) 0
#define MaskForeground(f)  PIX_MASK_DRAW

      image_pixmap_draw_cross (f, img->pixmap, 0, 0, img->width, img->height,
			       CrossForeground (f));
      if (img->mask)
	image_pixmap_draw_cross (f, img->mask, 0, 0, img->width, img->height,
				 MaskForeground (f));
    }
}


/* Build a mask for image IMG which is used on frame F.  FILE is the
   name of an image file, for error messages.  HOW determines how to
   determine the background color of IMG.  If it is a list '(R G B)',
   with R, G, and B being integers >= 0, take that as the color of the
   background.  Otherwise, determine the background color of IMG
   heuristically.  */

static void
image_build_heuristic_mask (struct frame *f, struct image *img,
                            Lisp_Object how)
{
  Emacs_Pix_Context ximg;
  Emacs_Pix_Container mask_img;
  int x, y;
  bool use_img_background;
  unsigned long bg = 0;

  if (img->mask)
    image_clear_image_1 (f, img, CLEAR_IMAGE_MASK);

  /* Create an image and pixmap serving as mask.  */
  if (! image_create_x_image_and_pixmap (f, img, img->width, img->height, 1,
					 &mask_img, 1))
    return;

  /* Get the X image or create a memory device context for IMG.  */
  ximg = image_get_x_image_or_dc (f, img, 0, &prev);

  /* Determine the background color of ximg.  If HOW is `(R G B)'
     take that as color.  Otherwise, use the image's background color. */
  use_img_background = 1;

  if (CONSP (how))
    {
      int rgb[3], i;

      for (i = 0; i < 3 && CONSP (how) && FIXNATP (XCAR (how)); ++i)
	{
	  rgb[i] = XFIXNAT (XCAR (how)) & 0xffff;
	  how = XCDR (how);
	}

      if (i == 3 && NILP (how))
	{
	  bg = lookup_rgb_color (f, rgb[0], rgb[1], rgb[2]);
	  use_img_background = 0;
	}
    }

  if (use_img_background)
    bg = four_corners_best (ximg, img->corners, img->width, img->height);

  /* Set all bits in mask_img to 1 whose color in ximg is different
     from the background color bg.  */
  for (y = 0; y < img->height; ++y)
    for (x = 0; x < img->width; ++x)
      PUT_PIXEL (mask_img, x, y, (GET_PIXEL (ximg, x, y) != bg
				  ? PIX_MASK_DRAW : PIX_MASK_RETAIN));
  /* Fill in the background_transparent field while we have the mask handy. */
  image_background_transparent (img, f, mask_img);

  /* Put mask_img into the image.  */
  image_put_x_image (f, img, mask_img, 1);

  image_unget_x_image_or_dc (img, 0, ximg, prev);
}


/***********************************************************************
		       PBM (mono, gray, color)
 ***********************************************************************/

/* Indices of image specification fields in pbm_format, below.  */

enum pbm_keyword_index
{
  PBM_TYPE,
  PBM_FILE,
  PBM_DATA,
  PBM_ASCENT,
  PBM_MARGIN,
  PBM_RELIEF,
  PBM_ALGORITHM,
  PBM_HEURISTIC_MASK,
  PBM_MASK,
  PBM_FOREGROUND,
  PBM_BACKGROUND,
  PBM_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword pbm_format[PBM_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversion",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":foreground",	IMAGE_STRING_OR_NIL_VALUE,		0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0}
};

/* Return true if OBJECT is a valid PBM image specification.  */

static bool
pbm_image_p (Lisp_Object object)
{
  struct image_keyword fmt[PBM_LAST];

  memcpy (fmt, pbm_format, sizeof fmt);

  if (!parse_image_spec (object, fmt, PBM_LAST, Qpbm))
    return 0;

  /* Must specify either :data or :file.  */
  return fmt[PBM_DATA].count + fmt[PBM_FILE].count == 1;
}


/* Get next char skipping comments in Netpbm header.  Returns -1 at
   end of input.  */

static int
pbm_next_char (char **s, char *end)
{
  while (*s < end)
    {
      unsigned char c = *(*s)++;
      if (c != '#')
	return c;
      while (*s < end)
	{
	  c = *(*s)++;
	  if (c == '\n' || c == '\r')
	    break;
	}
    }

  return -1;
}


/* Scan a decimal number from *S and return it.  Advance *S while
   reading the number.  END is the end of the string.  Value is -1 at
   end of input.  */

static int
pbm_scan_number (char **s, char *end)
{
  int c = 0, val = -1;

  /* Skip white-space.  */
  while ((c = pbm_next_char (s, end)) != -1 && c_isspace (c))
    ;

  if (c_isdigit (c))
    {
      /* Read decimal number.  */
      val = c - '0';
      while ((c = pbm_next_char (s, end)) != -1 && c_isdigit (c))
        val = 10 * val + c - '0';
    }

  return val;
}

/* Scan an index from *S and return it.  It is a one-byte unsigned
   index if !TWO_BYTE, and a two-byte big-endian unsigned index if
   TWO_BYTE.  */

static int
pbm_scan_index (char **s, bool two_byte)
{
  char *p = *s;
  unsigned char c0 = *p++;
  int n = c0;
  if (two_byte)
    {
      unsigned char c1 = *p++;
      n = (n << 8) + c1;
    }
  *s = p;
  return n;
}


/* Load PBM image IMG for use on frame F.  */

static bool
pbm_load (struct frame *f, struct image *img)
{
  bool raw_p;
  int x, y;
  int width, height, max_color_idx = 0;
  Lisp_Object specified_file;
  enum {PBM_MONO, PBM_GRAY, PBM_COLOR} type;
  char *contents = NULL;
  char *end, *p;
  Emacs_Pix_Container ximg;

  specified_file = image_spec_value (img->spec, QCfile, NULL);

  if (STRINGP (specified_file))
    {
      ptrdiff_t size;
      contents = slurp_image (specified_file, &size, "PBM");
      if (contents == NULL)
	return false;

      p = contents;
      end = contents + size;
    }
  else
    {
      Lisp_Object data;
      data = image_spec_value (img->spec, QCdata, NULL);
      if (!STRINGP (data))
	{
	  image_invalid_data_error (data);
	  return false;
	}
      p = SSDATA (data);
      end = p + SBYTES (data);
    }

  /* Check magic number.  */
  if (end - p < 2 || *p++ != 'P')
    {
      image_error ("Not a PBM image: `%s'", img->spec);
    error:
      xfree (contents);
      img->pixmap = NO_PIXMAP;
      return 0;
    }

  switch (*p++)
    {
    case '1':
      raw_p = 0, type = PBM_MONO;
      break;

    case '2':
      raw_p = 0, type = PBM_GRAY;
      break;

    case '3':
      raw_p = 0, type = PBM_COLOR;
      break;

    case '4':
      raw_p = 1, type = PBM_MONO;
      break;

    case '5':
      raw_p = 1, type = PBM_GRAY;
      break;

    case '6':
      raw_p = 1, type = PBM_COLOR;
      break;

    default:
      image_error ("Not a PBM image: `%s'", img->spec);
      goto error;
    }

  /* Read width, height, maximum color-component.  Characters
     starting with `#' up to the end of a line are ignored.  */
  width = pbm_scan_number (&p, end);
  height = pbm_scan_number (&p, end);

  if (type != PBM_MONO)
    {
      max_color_idx = pbm_scan_number (&p, end);
      if (max_color_idx > 65535 || max_color_idx < 0)
	{
	  image_error ("Unsupported maximum PBM color value");
	  goto error;
	}
    }

  if (!check_image_size (f, width, height))
    {
      image_size_error ();
      goto error;
    }

  if (!image_create_x_image_and_pixmap (f, img, width, height, 0, &ximg, 0))
    goto error;

  /* Initialize the color hash table.  */
  init_color_table ();

  if (type == PBM_MONO)
    {
      unsigned char c = 0;
      int g;
      struct image_keyword fmt[PBM_LAST];
      unsigned long fg = img->face_foreground;
      unsigned long bg = img->face_background;
      /* Parse the image specification.  */
      memcpy (fmt, pbm_format, sizeof fmt);
      parse_image_spec (img->spec, fmt, PBM_LAST, Qpbm);

      /* Get foreground and background colors, maybe allocate colors.  */
      if (fmt[PBM_FOREGROUND].count
	  && STRINGP (fmt[PBM_FOREGROUND].value))
	fg = image_alloc_image_color (f, img, fmt[PBM_FOREGROUND].value, fg);
      if (fmt[PBM_BACKGROUND].count
	  && STRINGP (fmt[PBM_BACKGROUND].value))
	{
	  bg = image_alloc_image_color (f, img, fmt[PBM_BACKGROUND].value, bg);
	  img->background = bg;
	  img->background_valid = 1;
	}

      {
	Emacs_Color fgbg[] = {{.pixel = fg}, {.pixel = bg}};
	image_query_colors (f, fgbg, countof (fgbg));
	fg = lookup_rgb_color (f, fgbg[0].red, fgbg[0].green, fgbg[0].blue);
	bg = lookup_rgb_color (f, fgbg[1].red, fgbg[1].green, fgbg[1].blue);
      }
      for (y = 0; y < height; ++y)
	for (x = 0; x < width; ++x)
	  {
	    if (raw_p)
	      {
		if ((x & 7) == 0)
		  {
		    if (p >= end)
		      {
			image_destroy_x_image (ximg);
			image_clear_image (f, img);
			image_error ("Invalid image size in image `%s'",
				     img->spec);
			goto error;
		      }
		    c = *p++;
		  }
		g = c & 0x80;
		c <<= 1;
	      }
	    else
	      {
		int c = 0;
		/* Skip white-space and comments.  */
		while ((c = pbm_next_char (&p, end)) != -1 && c_isspace (c))
		  ;

		if (c == '0' || c == '1')
		  g = c - '0';
		else
		  g = 0;
	      }

	    PUT_PIXEL (ximg, x, y, g ? fg : bg);
	  }
    }
  else
    {
      bool two_byte = 255 < max_color_idx;

      if (raw_p)
	{
	  ptrdiff_t expected_size;
	  bool bad = ckd_mul (&expected_size, height, width);
	  bad |= ckd_mul (&expected_size, expected_size,
			  (two_byte ? 2 : 1) * (type == PBM_COLOR ? 3 : 1));
	  bad |= end - p < expected_size;
	  if (bad)
	    {
	      image_destroy_x_image (ximg);
	      image_clear_image (f, img);
	      image_error ("Invalid image size in image `%s'", img->spec);
	      goto error;
	    }
	}

      for (y = 0; y < height; ++y)
	for (x = 0; x < width; ++x)
	  {
	    int r, g, b;

	    if (type == PBM_GRAY && raw_p)
	      r = g = b = pbm_scan_index (&p, two_byte);
	    else if (type == PBM_GRAY)
	      r = g = b = pbm_scan_number (&p, end);
	    else if (raw_p)
	      {
		r = pbm_scan_index (&p, two_byte);
		g = pbm_scan_index (&p, two_byte);
		b = pbm_scan_index (&p, two_byte);
	      }
	    else
	      {
		r = pbm_scan_number (&p, end);
		g = pbm_scan_number (&p, end);
		b = pbm_scan_number (&p, end);
	      }

	    if (r < 0 || g < 0 || b < 0)
	      {
		image_destroy_x_image (ximg);
		image_error ("Invalid pixel value in image `%s'", img->spec);
		goto error;
	      }

	    /* RGB values are now in the range 0..max_color_idx.
	       Scale this to the range 0..0xffff supported by X.  */
	    r = (double) r * 65535 / max_color_idx;
	    g = (double) g * 65535 / max_color_idx;
	    b = (double) b * 65535 / max_color_idx;
	    PUT_PIXEL (ximg, x, y, lookup_rgb_color (f, r, g, b));
	  }
    }

  img->width = width;
  img->height = height;

  /* Maybe fill in the background field while we have ximg handy.  */

  if (NILP (image_spec_value (img->spec, QCbackground, NULL)))
    /* Casting avoids a GCC warning.  */
    IMAGE_BACKGROUND (img, f, PIX_CONTAINER_TO_CONTEXT (ximg));

  /* Put ximg into the image.  */
  image_put_x_image (f, img, ximg, 0);

  /* X and W32 versions did it here, MAC version above.  ++kfs
     img->width = width;
     img->height = height; */

  xfree (contents);
  return 1;
}


/***********************************************************************
			    NATIVE IMAGE HANDLING
 ***********************************************************************/

/***********************************************************************
				 PNG
 ***********************************************************************/

#if defined (HAVE_PNG)

/* Indices of image specification fields in png_format, below.  */

enum png_keyword_index
{
  PNG_TYPE,
  PNG_DATA,
  PNG_FILE,
  PNG_ASCENT,
  PNG_MARGIN,
  PNG_RELIEF,
  PNG_ALGORITHM,
  PNG_HEURISTIC_MASK,
  PNG_MASK,
  PNG_BACKGROUND,
  PNG_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword png_format[PNG_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversion",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0}
};

/* Return true if OBJECT is a valid PNG image specification.  */

static bool
png_image_p (Lisp_Object object)
{
  struct image_keyword fmt[PNG_LAST];
  memcpy (fmt, png_format, sizeof fmt);

  if (!parse_image_spec (object, fmt, PNG_LAST, Qpng))
    return 0;

  /* Must specify either the :data or :file keyword.  */
  return fmt[PNG_FILE].count + fmt[PNG_DATA].count == 1;
}

#endif /* HAVE_PNG */


#ifdef HAVE_PNG

/* Fast implementations of setjmp and longjmp.  Although setjmp and longjmp
   will do, POSIX _setjmp and _longjmp (if available) are often faster.
   Do not use sys_setjmp, as PNG supports only jmp_buf.
   It's OK if the longjmp substitute restores the signal mask.  */
# ifdef HAVE__SETJMP
#  define FAST_SETJMP(j) _setjmp (j)
#  define FAST_LONGJMP _longjmp
# else
#  define FAST_SETJMP(j) setjmp (j)
#  define FAST_LONGJMP longjmp
# endif

# if PNG_LIBPNG_VER < 10500
#  define PNG_LONGJMP(ptr) FAST_LONGJMP ((ptr)->jmpbuf, 1)
#  define PNG_JMPBUF(ptr) ((ptr)->jmpbuf)
# else
/* In libpng version 1.5, the jmpbuf member is hidden. (Bug#7908)  */
#  define PNG_LONGJMP(ptr) png_longjmp (ptr, 1)
#  define PNG_JMPBUF(ptr) \
     (*png_set_longjmp_fn (ptr, FAST_LONGJMP, sizeof (jmp_buf)))
# endif

/* Error and warning handlers installed when the PNG library
   is initialized.  */

static AVOID
my_png_error (png_struct *png_ptr, const char *msg)
{
  eassert (png_ptr != NULL);
  /* Avoid compiler warning about deprecated direct access to
     png_ptr's fields in libpng versions 1.4.x.  */
  image_error ("PNG error: %s", build_string (msg));
  PNG_LONGJMP (png_ptr);
}


static void
my_png_warning (png_struct *png_ptr, const char *msg)
{
  eassert (png_ptr != NULL);
  image_error ("PNG warning: %s", build_string (msg));
}

/* Memory source for PNG decoding.  */

struct png_memory_storage
{
  unsigned char *bytes;		/* The data       */
  ptrdiff_t len;		/* How big is it? */
  ptrdiff_t index;		/* Where are we?  */
};


/* Function set as reader function when reading PNG image from memory.
   PNG_PTR is a pointer to the PNG control structure.  Copy LENGTH
   bytes from the input to DATA.  */

static void
png_read_from_memory (png_structp png_ptr, png_bytep data, png_size_t length)
{
  struct png_memory_storage *tbr = png_get_io_ptr (png_ptr);

  if (length > tbr->len - tbr->index)
    png_error (png_ptr, "Read error");

  memcpy (data, tbr->bytes + tbr->index, length);
  tbr->index = tbr->index + length;
}


/* Function set as reader function when reading PNG image from a file.
   PNG_PTR is a pointer to the PNG control structure.  Copy LENGTH
   bytes from the input to DATA.  */

static void
png_read_from_file (png_structp png_ptr, png_bytep data, png_size_t length)
{
  FILE *fp = png_get_io_ptr (png_ptr);

  if (fread (data, 1, length, fp) < length)
    png_error (png_ptr, "Read error");
}


/* Load PNG image IMG for use on frame F.  Value is true if
   successful.  */

struct png_load_context
{
  /* These are members so that longjmp doesn't munge local variables.  */
  png_struct *png_ptr;
  png_info *info_ptr;
  png_info *end_info;
  FILE *fp;
  png_byte *pixels;
  png_byte **rows;
};

static bool
png_load_body (struct frame *f, struct image *img, struct png_load_context *c)
{
  Lisp_Object specified_file, specified_data;
  FILE *fp = NULL;
  int x, y;
  ptrdiff_t i;
  png_struct *png_ptr;
  png_info *info_ptr = NULL, *end_info = NULL;
  png_byte sig[8];
  png_byte *pixels = NULL;
  png_byte **rows = NULL;
  png_uint_32 width, height;
  int bit_depth, color_type, interlace_type;
  png_byte channels;
  png_uint_32 row_bytes;
  struct png_memory_storage tbr;  /* Data to be read */
  ptrdiff_t nbytes;
  Emacs_Pix_Container ximg;

  /* Find out what file to load.  */
  specified_file = image_spec_value (img->spec, QCfile, NULL);
  specified_data = image_spec_value (img->spec, QCdata, NULL);

  if (NILP (specified_data))
    {
      int fd;
      Lisp_Object file = image_find_image_file (specified_file);

      if (!STRINGP (file)
	  || (fd = emacs_open (SSDATA (ENCODE_FILE (file)),
			       O_RDONLY, 0)) < 0)
	{
	  image_not_found_error (specified_file);
	  return false;
	}

      /* Open the image file.  */
      fp = emacs_fdopen (fd, "rb");
      if (!fp)
	{
	  image_error ("Cannot open image file `%s'", file);
	  return 0;
	}

      /* Check PNG signature.  */
      if (fread (sig, 1, sizeof sig, fp) != sizeof sig
	  || png_sig_cmp (sig, 0, sizeof sig))
	{
	  emacs_fclose (fp);
	  image_error ("Not a PNG file: `%s'", file);
	  return 0;
	}
    }
  else
    {
      if (!STRINGP (specified_data))
	{
	  image_invalid_data_error (specified_data);
	  return false;
	}

      /* Read from memory.  */
      tbr.bytes = SDATA (specified_data);
      tbr.len = SBYTES (specified_data);
      tbr.index = 0;

      /* Check PNG signature.  */
      if (tbr.len < sizeof sig
	  || png_sig_cmp (tbr.bytes, 0, sizeof sig))
	{
	  image_error ("Not a PNG image: `%s'", img->spec);
	  return 0;
	}

      /* Need to skip past the signature.  */
      tbr.bytes += sizeof (sig);
    }

  /* Initialize read and info structs for PNG lib.  */
  png_ptr = png_create_read_struct (PNG_LIBPNG_VER_STRING,
				       NULL, my_png_error,
				       my_png_warning);
  if (png_ptr)
    {
      info_ptr = png_create_info_struct (png_ptr);
      end_info = png_create_info_struct (png_ptr);
    }

  c->png_ptr = png_ptr;
  c->info_ptr = info_ptr;
  c->end_info = end_info;
  c->fp = fp;
  c->pixels = pixels;
  c->rows = rows;

  if (! (info_ptr && end_info))
    {
      png_destroy_read_struct (&c->png_ptr, &c->info_ptr, &c->end_info);
      png_ptr = 0;
    }
  if (! png_ptr)
    {
      if (fp) emacs_fclose (fp);
      return 0;
    }

  /* Set error jump-back.  We come back here when the PNG library
     detects an error.  */

  struct png_load_context *volatile c_volatile = c;
  if (FAST_SETJMP (PNG_JMPBUF (png_ptr)))
    {
    error:
      c = c_volatile;
      if (c->png_ptr)
	png_destroy_read_struct (&c->png_ptr, &c->info_ptr, &c->end_info);
      xfree (c->pixels);
      xfree (c->rows);
      if (c->fp)
	emacs_fclose (c->fp);
      return 0;
    }

#if GCC_LINT && __GNUC__ && !__clang__
  /* These useless assignments pacify GCC 14.2.1 x86-64
     <https://gcc.gnu.org/bugzilla/show_bug.cgi?id=21161>.  */
  c = c_volatile;
  fp = c->fp;
#endif

  /* Read image info.  */
  if (!NILP (specified_data))
    png_set_read_fn (png_ptr, &tbr, png_read_from_memory);
  else
    png_set_read_fn (png_ptr, fp, png_read_from_file);

  png_set_sig_bytes (png_ptr, sizeof sig);
  png_read_info (png_ptr, info_ptr);
  png_get_IHDR (png_ptr, info_ptr, &width, &height, &bit_depth, &color_type,
		&interlace_type, NULL, NULL);

  if (! (width <= INT_MAX && height <= INT_MAX
	 && check_image_size (f, width, height)))
    {
      image_size_error ();
      goto error;
    }

  /* Create the X image and pixmap now, so that the work below can be
     omitted if the image is too large for X.  */
  if (!image_create_x_image_and_pixmap (f, img, width, height, 0, &ximg, 0))
    goto error;

  /* This function is easier to write if we only have to handle
     one data format: RGB or RGBA with 8 bits per channel.  Let's
     transform other formats into that format.  */

  /* Strip more than 8 bits per channel.  */
  if (bit_depth == 16)
    png_set_strip_16 (png_ptr);

  /* Expand data to 24 bit RGB, or 8 bit grayscale, with alpha channel
     if available.  */
  png_set_expand (png_ptr);

  /* Convert grayscale images to RGB.  */
  if (color_type == PNG_COLOR_TYPE_GRAY
      || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
    png_set_gray_to_rgb (png_ptr);

  /* The terminal displays the alpha channel, so keep it unless the
     user specified `:background', in which case combine the image
     with that color.  */
  {
    Lisp_Object specified_bg
      = image_spec_value (img->spec, QCbackground, NULL);
    Emacs_Color color;

    if (STRINGP (specified_bg)
	&& image_defined_color (f, SSDATA (specified_bg), &color))
      {
	int shift = bit_depth == 16 ? 0 : 8;
	png_color_16 bg = { 0 };
	bg.red = color.red >> shift;
	bg.green = color.green >> shift;
	bg.blue = color.blue >> shift;

	png_set_background (png_ptr, &bg,
			    PNG_BACKGROUND_GAMMA_SCREEN, 0, 1.0);
      }
  }

  png_set_interlace_handling (png_ptr);
  png_read_update_info (png_ptr, info_ptr);

  /* Get number of channels.  Valid values are 1 for grayscale images
     and images with a palette, 2 for grayscale images with transparency
     information (alpha channel), 3 for RGB images, and 4 for RGB
     images with alpha channel, i.e. RGBA.  If conversions above were
     sufficient we should only have 3 or 4 channels here.  */
  channels = png_get_channels (png_ptr, info_ptr);
  eassert (channels == 3 || channels == 4);

  /* Number of bytes needed for one row of the image.  */
  row_bytes = png_get_rowbytes (png_ptr, info_ptr);

  /* Allocate memory for the image.  */
  if (ckd_mul (&nbytes, row_bytes, sizeof *pixels)
      || ckd_mul (&nbytes, nbytes, height))
    memory_full_up ();
  c->pixels = pixels = xmalloc (nbytes);
  c->rows = rows = xmalloc (height * sizeof *rows);
  for (i = 0; i < height; ++i)
    rows[i] = pixels + i * row_bytes;

  /* Read the entire image.  */
  png_read_image (png_ptr, rows);
  png_read_end (png_ptr, info_ptr);
  if (fp)
    {
      emacs_fclose (fp);
      c->fp = NULL;
    }

  /* Create an image and pixmap serving as mask if the PNG image
     contains an alpha channel.  */
  Emacs_Pix_Container mask_img = NULL;
  if (channels == 4
      && !image_create_x_image_and_pixmap (f, img, width, height, 1,
					   &mask_img, 1))
    {
      image_destroy_x_image (ximg);
      image_clear_image_1 (f, img, CLEAR_IMAGE_PIXMAP);
      goto error;
    }

  /* Fill the X image and mask from PNG data.  */
  init_color_table ();

  for (y = 0; y < height; ++y)
    {
      png_byte *p = rows[y];

      for (x = 0; x < width; ++x)
	{
	  int r, g, b;

	  r = *p++ << 8;
	  g = *p++ << 8;
	  b = *p++ << 8;
	  PUT_PIXEL (ximg, x, y, lookup_rgb_color (f, r, g, b));
	  /* The mask holds the alpha channel, with all its levels of
	     partial transparency.  */
	  if (channels == 4)
	    {
	      if (mask_img)
		PUT_PIXEL (mask_img, x, y, *p);
	      ++p;
	    }
	}
    }

  if (NILP (image_spec_value (img->spec, QCbackground, NULL)))
    /* Set IMG's background color from the PNG image, unless the user
       overrode it.  */
    {
      png_color_16 *bg;
      if (png_get_bKGD (png_ptr, info_ptr, &bg))
	{
	  Lisp_Object color_name
	    = make_color_name (bg->red, bg->green, bg->blue);
	  img->background = image_alloc_image_color (f, img, color_name, 0);
	  img->background_valid = 1;
	}
    }

  /* Clean up.  */
  png_destroy_read_struct (&c->png_ptr, &c->info_ptr, &c->end_info);
  xfree (rows);
  xfree (pixels);

  img->width = width;
  img->height = height;

  /* Maybe fill in the background field while we have ximg handy.  */
  IMAGE_BACKGROUND (img, f, PIX_CONTAINER_TO_CONTEXT (ximg));

  /* Put ximg into the image.  */
  image_put_x_image (f, img, ximg, 0);

  /* Same for the mask.  */
  if (mask_img)
    {
      /* Fill in the background_transparent field while we have the
	 mask handy.  Casting avoids a GCC warning.  */
      image_background_transparent (img, f, PIX_CONTAINER_TO_CONTEXT (mask_img));

      image_put_x_image (f, img, mask_img, 1);
    }

  return 1;
}

static bool
png_load (struct frame *f, struct image *img)
{
  struct png_load_context c;
  return png_load_body (f, img, &c);
}

#endif /* HAVE_PNG */



/***********************************************************************
				 JPEG
 ***********************************************************************/

#if defined (HAVE_JPEG)

/* Indices of image specification fields in jpeg_format, below.  */

enum jpeg_keyword_index
{
  JPEG_TYPE,
  JPEG_DATA,
  JPEG_FILE,
  JPEG_ASCENT,
  JPEG_MARGIN,
  JPEG_RELIEF,
  JPEG_ALGORITHM,
  JPEG_HEURISTIC_MASK,
  JPEG_MASK,
  JPEG_BACKGROUND,
  JPEG_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword jpeg_format[JPEG_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversions",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0}
};

/* Return true if OBJECT is a valid JPEG image specification.  */

static bool
jpeg_image_p (Lisp_Object object)
{
  struct image_keyword fmt[JPEG_LAST];

  memcpy (fmt, jpeg_format, sizeof fmt);

  if (!parse_image_spec (object, fmt, JPEG_LAST, Qjpeg))
    return 0;

  /* Must specify either the :data or :file keyword.  */
  return fmt[JPEG_FILE].count + fmt[JPEG_DATA].count == 1;
}

#endif /* HAVE_JPEG */

#ifdef HAVE_JPEG

/* Work around a warning about HAVE_STDLIB_H being redefined in
   jconfig.h.  */
# ifdef HAVE_STDLIB_H
#  undef HAVE_STDLIB_H
# endif

/* rpcndr.h (via windows.h) and jpeglib.h both define boolean types.
   Some versions of jpeglib try to detect whether rpcndr.h is loaded,
   using the Windows boolean type instead of the jpeglib boolean type
   if so.  Cygwin jpeglib, however, doesn't try to detect whether its
   headers are included along with windows.h, so under Cygwin, jpeglib
   attempts to define a conflicting boolean type.  Worse, forcing
   Cygwin jpeglib headers to use the Windows boolean type doesn't work
   because it created an ABI incompatibility between the
   already-compiled jpeg library and the header interface definition.

   The best we can do is to define jpeglib's boolean type to a
   different name.  This name, jpeg_boolean, remains in effect through
   the rest of image.c.
*/
# include <jpeglib.h>
# include <jerror.h>

struct my_jpeg_error_mgr
{
  struct jpeg_error_mgr pub;
  sys_jmp_buf setjmp_buffer;

  /* The remaining members are so that longjmp doesn't munge local
     variables.  */
  struct jpeg_decompress_struct cinfo;
  enum
    {
      MY_JPEG_ERROR_EXIT,
      MY_JPEG_INVALID_IMAGE_SIZE,
      MY_JPEG_CANNOT_CREATE_X
    } failure_code;
};


static AVOID
my_error_exit (j_common_ptr cinfo)
{
  struct my_jpeg_error_mgr *mgr = (struct my_jpeg_error_mgr *) cinfo->err;
  mgr->failure_code = MY_JPEG_ERROR_EXIT;
  sys_longjmp (mgr->setjmp_buffer, 1);
}


/* Init source method for JPEG data source manager.  Called by
   jpeg_read_header before any data is actually read.  See
   libjpeg.doc from the JPEG lib distribution.  */

static void
our_common_init_source (j_decompress_ptr cinfo)
{
}


/* Method to terminate data source.  Called by
   jpeg_finish_decompress after all data has been processed.  */

static void
our_common_term_source (j_decompress_ptr cinfo)
{
}


/* Fill input buffer method for JPEG data source manager.  Called
   whenever more data is needed.  We read the whole image in one step,
   so this only adds a fake end of input marker at the end.  */

static JOCTET our_memory_buffer[2];

static boolean
our_memory_fill_input_buffer (j_decompress_ptr cinfo)
{
  /* Insert a fake EOI marker.  */
  struct jpeg_source_mgr *src = cinfo->src;

  our_memory_buffer[0] = (JOCTET) 0xFF;
  our_memory_buffer[1] = (JOCTET) JPEG_EOI;

  src->next_input_byte = our_memory_buffer;
  src->bytes_in_buffer = 2;
  return 1;
}


/* Method to skip over NUM_BYTES bytes in the image data.  CINFO->src
   is the JPEG data source manager.  */

static void
our_memory_skip_input_data (j_decompress_ptr cinfo, long int num_bytes)
{
  struct jpeg_source_mgr *src = cinfo->src;

  if (src)
    {
      if (num_bytes > src->bytes_in_buffer)
	ERREXIT (cinfo, JERR_INPUT_EOF);

      src->bytes_in_buffer -= num_bytes;
      src->next_input_byte += num_bytes;
    }
}


/* Set up the JPEG lib for reading an image from DATA which contains
   LEN bytes.  CINFO is the decompression info structure created for
   reading the image.  */

static void
jpeg_memory_src (j_decompress_ptr cinfo, JOCTET *data, ptrdiff_t len)
{
  struct jpeg_source_mgr *src = cinfo->src;

  if (! src)
    {
      /* First time for this JPEG object?  */
      src = cinfo->mem->alloc_small ((j_common_ptr) cinfo,
				     JPOOL_PERMANENT, sizeof *src);
      cinfo->src = src;
      src->next_input_byte = data;
    }

  src->init_source = our_common_init_source;
  src->fill_input_buffer = our_memory_fill_input_buffer;
  src->skip_input_data = our_memory_skip_input_data;
  src->resync_to_restart = jpeg_resync_to_restart; /* Use default method.  */
  src->term_source = our_common_term_source;
  src->bytes_in_buffer = len;
  src->next_input_byte = data;
}


struct jpeg_stdio_mgr
{
  struct jpeg_source_mgr mgr;
  boolean finished;
  FILE *file;
  JOCTET *buffer;
};


/* Size of buffer to read JPEG from file.
   Not too big, as we want to use alloc_small.  */
#define JPEG_STDIO_BUFFER_SIZE 8192


/* Fill input buffer method for JPEG data source manager.  Called
   whenever more data is needed.  The data is read from a FILE *.  */

static boolean
our_stdio_fill_input_buffer (j_decompress_ptr cinfo)
{
  struct jpeg_stdio_mgr *src;

  src = (struct jpeg_stdio_mgr *) cinfo->src;
  if (!src->finished)
    {
      ptrdiff_t bytes;

      bytes = fread (src->buffer, 1, JPEG_STDIO_BUFFER_SIZE, src->file);
      if (bytes > 0)
        src->mgr.bytes_in_buffer = bytes;
      else
        {
          WARNMS (cinfo, JWRN_JPEG_EOF);
          src->finished = 1;
          src->buffer[0] = (JOCTET) 0xFF;
          src->buffer[1] = (JOCTET) JPEG_EOI;
          src->mgr.bytes_in_buffer = 2;
        }
      src->mgr.next_input_byte = src->buffer;
    }

  return 1;
}


/* Method to skip over NUM_BYTES bytes in the image data.  CINFO->src
   is the JPEG data source manager.  */

static void
our_stdio_skip_input_data (j_decompress_ptr cinfo, long int num_bytes)
{
  struct jpeg_stdio_mgr *src;
  src = (struct jpeg_stdio_mgr *) cinfo->src;

  while (num_bytes > 0 && !src->finished)
    {
      if (num_bytes <= src->mgr.bytes_in_buffer)
        {
          src->mgr.bytes_in_buffer -= num_bytes;
          src->mgr.next_input_byte += num_bytes;
          break;
        }
      else
        {
          num_bytes -= src->mgr.bytes_in_buffer;
          src->mgr.bytes_in_buffer = 0;
          src->mgr.next_input_byte = NULL;

          our_stdio_fill_input_buffer (cinfo);
        }
    }
}


/* Set up the JPEG lib for reading an image from a FILE *.
   CINFO is the decompression info structure created for
   reading the image.  */

static void
jpeg_file_src (j_decompress_ptr cinfo, FILE *fp)
{
  struct jpeg_stdio_mgr *src = (struct jpeg_stdio_mgr *) cinfo->src;

  if (! src)
    {
      /* First time for this JPEG object?  */
      src = cinfo->mem->alloc_small ((j_common_ptr) cinfo,
				     JPOOL_PERMANENT, sizeof *src);
      cinfo->src = (struct jpeg_source_mgr *) src;
      src->buffer = cinfo->mem->alloc_small ((j_common_ptr) cinfo,
					     JPOOL_PERMANENT,
					     JPEG_STDIO_BUFFER_SIZE);
    }

  src->file = fp;
  src->finished = 0;
  src->mgr.init_source = our_common_init_source;
  src->mgr.fill_input_buffer = our_stdio_fill_input_buffer;
  src->mgr.skip_input_data = our_stdio_skip_input_data;
  src->mgr.resync_to_restart = jpeg_resync_to_restart; /* Use default.  */
  src->mgr.term_source = our_common_term_source;
  src->mgr.bytes_in_buffer = 0;
  src->mgr.next_input_byte = NULL;
}

/* Load image IMG for use on frame F.  Patterned after example.c
   from the JPEG lib.  */

static bool
jpeg_load_body (struct frame *f, struct image *img,
		struct my_jpeg_error_mgr *mgr)
{
  Lisp_Object specified_file, specified_data;
  FILE *fp = NULL;
  JSAMPARRAY buffer;
  int row_stride, x, y;
  int width, height, ncomp;
  int ir, ig, ib;
  Emacs_Pix_Container volatile ximg_volatile = NULL;

  /* Open the JPEG file.  */
  specified_file = image_spec_value (img->spec, QCfile, NULL);
  specified_data = image_spec_value (img->spec, QCdata, NULL);

  if (NILP (specified_data))
    {
      int fd;
      Lisp_Object file = image_find_image_file (specified_file);
      if (!STRINGP (file)
	  || (fd = emacs_open (SSDATA (ENCODE_FILE (file)),
			       O_RDONLY, 0)) < 0)
	{
	  image_not_found_error (specified_file);
	  return false;
	}

      fp = emacs_fdopen (fd, "rb");
      if (fp == NULL)
	{
	  image_error ("Cannot open `%s'", file);
	  return 0;
	}
    }
  else if (!STRINGP (specified_data))
    {
      image_invalid_data_error (specified_data);
      return false;
    }

  /* Customize libjpeg's error handling to call my_error_exit when an
     error is detected.  This function will perform a longjmp.  */
  mgr->cinfo.err = jpeg_std_error (&mgr->pub);
  mgr->pub.error_exit = my_error_exit;
  struct my_jpeg_error_mgr *volatile mgr_volatile = mgr;
  struct image *volatile img_volatile = img;
  FILE *volatile fp_volatile = fp;
  if (sys_setjmp (mgr->setjmp_buffer))
    {
      mgr = mgr_volatile;
      img = img_volatile;
      fp = fp_volatile;

      switch (mgr->failure_code)
	{
	case MY_JPEG_ERROR_EXIT:
	  {
	    char buf[JMSG_LENGTH_MAX];
	    mgr->cinfo.err->format_message ((j_common_ptr) &mgr->cinfo, buf);
	    image_error ("Error reading JPEG image `%s': %s",
			 img->spec, build_string (buf));
	    break;
	  }

	case MY_JPEG_INVALID_IMAGE_SIZE:
	  image_size_error ();
	  break;

	case MY_JPEG_CANNOT_CREATE_X:
	  break;
	}

      /* Close the input file and destroy the JPEG object.  */
      if (fp)
	emacs_fclose (fp);
      jpeg_destroy_decompress (&mgr->cinfo);

      /* If we already have an XImage, free that.  */
      Emacs_Pix_Container ximg = ximg_volatile;
      if (ximg)
	image_destroy_x_image (ximg);
      /* Free pixmap and colors.  */
      image_clear_image (f, img);
      return 0;
    }

#if GCC_LINT && __GNUC__ && !__clang__
  /* These useless assignments pacify GCC 14.2.1 x86-64
     <https://gcc.gnu.org/bugzilla/show_bug.cgi?id=21161>.  */
  mgr = mgr_volatile;
  img = img_volatile;
  fp = fp_volatile;
#endif

  /* Create the JPEG decompression object.  Let it read from fp.
	 Read the JPEG image header.  */
  jpeg_CreateDecompress (&mgr->cinfo, JPEG_LIB_VERSION, sizeof *&mgr->cinfo);

  if (NILP (specified_data))
    jpeg_file_src (&mgr->cinfo, fp);
  else
    jpeg_memory_src (&mgr->cinfo, SDATA (specified_data),
		     SBYTES (specified_data));

  jpeg_read_header (&mgr->cinfo, 1);

  /* Start decompression.  */
  jpeg_start_decompress (&mgr->cinfo);
  width = img->width = mgr->cinfo.output_width;
  height = img->height = mgr->cinfo.output_height;
  ncomp = mgr->cinfo.output_components;
  if (ncomp > 2)
    ir = 0, ig = 1, ib = 2;
  else if (ncomp > 1)
    ir = 0, ig = 1, ib = 0;
  else
    ir = 0, ig = 0, ib = 0;

  if (!check_image_size (f, width, height))
    {
      mgr->failure_code = MY_JPEG_INVALID_IMAGE_SIZE;
      sys_longjmp (mgr->setjmp_buffer, 1);
    }

  /* Create X image and pixmap.  */
  Emacs_Pix_Container ximg;
  bool ximg_ok = image_create_x_image_and_pixmap (f, img, width, height, 0,
						  &ximg, 0);
  ximg_volatile = ximg;
  if (!ximg_ok)
    {
      mgr->failure_code = MY_JPEG_CANNOT_CREATE_X;
      sys_longjmp (mgr->setjmp_buffer, 1);
    }

  /* Allocate scanlines buffer and Emacs color table.  */
  row_stride = width * ncomp;
  buffer = mgr->cinfo.mem->alloc_sarray ((j_common_ptr) &mgr->cinfo,
					 JPOOL_IMAGE, row_stride, 1);
  init_color_table ();

  /* Fill the X image from JPEG data.  */
  for (y = 0; y < height; ++y)
    {
      jpeg_read_scanlines (&mgr->cinfo, buffer, 1);
      for (x = 0; x < width; ++x)
	{
	  int off = x * ncomp;
	  /* Multiply RGB values with 255 because X expects RGB values
	     in the range 0..0xffff.  */
	  int r = buffer[0][off + ir] << 8;
	  int g = buffer[0][off + ig] << 8;
	  int b = buffer[0][off + ib] << 8;
	  PUT_PIXEL (ximg, x, y, lookup_rgb_color (f, r, g, b));
	}
    }

  /* Clean up.  */
  jpeg_finish_decompress (&mgr->cinfo);
  jpeg_destroy_decompress (&mgr->cinfo);
  if (fp)
    emacs_fclose (fp);

  /* Maybe fill in the background field while we have ximg handy. */
  if (NILP (image_spec_value (img->spec, QCbackground, NULL)))
    IMAGE_BACKGROUND (img, f, PIX_CONTAINER_TO_CONTEXT (ximg));

  /* Put ximg into the image.  */
  image_put_x_image (f, img, ximg, 0);
  return 1;
}

static bool
jpeg_load (struct frame *f, struct image *img)
{
  struct my_jpeg_error_mgr mgr;
  return jpeg_load_body (f, img, &mgr);
}

#endif /* !HAVE_JPEG */



/***********************************************************************
				 TIFF
 ***********************************************************************/

#if defined (HAVE_TIFF)

/* Indices of image specification fields in tiff_format, below.  */

enum tiff_keyword_index
{
  TIFF_TYPE,
  TIFF_DATA,
  TIFF_FILE,
  TIFF_ASCENT,
  TIFF_MARGIN,
  TIFF_RELIEF,
  TIFF_ALGORITHM,
  TIFF_HEURISTIC_MASK,
  TIFF_MASK,
  TIFF_BACKGROUND,
  TIFF_INDEX,
  TIFF_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword tiff_format[TIFF_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversions",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0},
  {":index",		IMAGE_NON_NEGATIVE_INTEGER_VALUE,	0}
};

/* Return true if OBJECT is a valid TIFF image specification.  */

static bool
tiff_image_p (Lisp_Object object)
{
  struct image_keyword fmt[TIFF_LAST];
  memcpy (fmt, tiff_format, sizeof fmt);

  if (!parse_image_spec (object, fmt, TIFF_LAST, Qtiff))
    return 0;

  /* Must specify either the :data or :file keyword.  */
  return fmt[TIFF_FILE].count + fmt[TIFF_DATA].count == 1;
}

#endif /* HAVE_TIFF */

#ifdef HAVE_TIFF

# include <tiffio.h>

/* libtiff version 4.3.0 deprecated uint32 typedef.  */
#if TIFFLIB_VERSION >= 20210416
# define UINT32 uint32_t
#else
# define UINT32 uint32
#endif

/* Reading from a memory buffer for TIFF images Based on the PNG
   memory source, but we have to provide a lot of extra functions.
   Blah.

   We really only need to implement read and seek, but I am not
   convinced that the TIFF library is smart enough not to destroy
   itself if we only hand it the function pointers we need to
   override.  */

typedef struct
{
  unsigned char *bytes;
  ptrdiff_t len;
  ptrdiff_t index;
}
tiff_memory_source;

static tsize_t
tiff_read_from_memory (thandle_t data, tdata_t buf, tsize_t size)
{
  tiff_memory_source *src = (tiff_memory_source *) data;

  size = min (size, src->len - src->index);
  memcpy (buf, src->bytes + src->index, size);
  src->index += size;
  return size;
}

static tsize_t
tiff_write_from_memory (thandle_t data, tdata_t buf, tsize_t size)
{
  return -1;
}

static toff_t
tiff_seek_in_memory (thandle_t data, toff_t off, int whence)
{
  tiff_memory_source *src = (tiff_memory_source *) data;
  ptrdiff_t idx;

  switch (whence)
    {
    case SEEK_SET:		/* Go from beginning of source.  */
      idx = off;
      break;

    case SEEK_END:		/* Go from end of source.  */
      idx = src->len + off;
      break;

    case SEEK_CUR:		/* Go from current position.  */
      idx = src->index + off;
      break;

    default:			/* Invalid `whence'.   */
      return -1;
    }

  if (idx > src->len || idx < 0)
    return -1;

  src->index = idx;
  return src->index;
}

static int
tiff_close_memory (thandle_t data)
{
  /* NOOP */
  return 0;
}

static int
tiff_mmap_memory (thandle_t data, tdata_t *pbase, toff_t *psize)
{
  /* It is already _IN_ memory. */
  return 0;
}

static void
tiff_unmap_memory (thandle_t data, tdata_t base, toff_t size)
{
  /* We don't need to do this. */
}

static toff_t
tiff_size_of_memory (thandle_t data)
{
  return ((tiff_memory_source *) data)->len;
}

/* GCC 3.x on x86 Windows targets has a bug that triggers an internal
   compiler error compiling tiff_handler, see Bugzilla bug #17406
   (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=17406).  Declaring
   this function as external works around that problem.  */
# if defined (__MINGW32__) && __GNUC__ == 3
#  define MINGW_STATIC
# else
#  define MINGW_STATIC static
# endif

MINGW_STATIC void
tiff_handler (const char *, const char *, const char *, va_list)
  ATTRIBUTE_FORMAT_PRINTF (3, 0);
MINGW_STATIC void
tiff_handler (const char *log_format, const char *title,
	      const char *format, va_list ap)
{
  /* doprnt is not suitable here, as TIFF handlers are called from
     libtiff and are passed arbitrary printf directives.  Instead, use
     vsnprintf, taking care to be portable to nonstandard environments
     where vsnprintf returns -1 on buffer overflow.  Since it's just a
     log entry, it's OK to truncate it.  */
  char buf[4000];
  int len = vsnprintf (buf, sizeof buf, format, ap);
  image_error (log_format, build_string (title),
	       make_string (buf, max (0, min (len, sizeof buf - 1))));
}
# undef MINGW_STATIC

static void tiff_error_handler (const char *, const char *, va_list)
  ATTRIBUTE_FORMAT_PRINTF (2, 0);
static void
tiff_error_handler (const char *title, const char *format, va_list ap)
{
  tiff_handler ("TIFF error: %s %s", title, format, ap);
}


static void tiff_warning_handler (const char *, const char *, va_list)
  ATTRIBUTE_FORMAT_PRINTF (2, 0);
static void
tiff_warning_handler (const char *title, const char *format, va_list ap)
{
  tiff_handler ("TIFF warning: %s %s", title, format, ap);
}


/* Load TIFF image IMG for use on frame F.  Value is true if
   successful.  */

static bool
tiff_load (struct frame *f, struct image *img)
{
  Lisp_Object specified_file;
  Lisp_Object specified_data;
  TIFF *tiff;
  int width, height, x, y, count;
  UINT32 *buf;
  int rc;
  Emacs_Pix_Container ximg;
  tiff_memory_source memsrc;
  Lisp_Object image;

  specified_file = image_spec_value (img->spec, QCfile, NULL);
  specified_data = image_spec_value (img->spec, QCdata, NULL);

  TIFFSetErrorHandler ((TIFFErrorHandler) tiff_error_handler);
  TIFFSetWarningHandler ((TIFFErrorHandler) tiff_warning_handler);

  if (NILP (specified_data))
    {
      /* Read from a file */
      Lisp_Object file = image_find_image_file (specified_file);
      if (!STRINGP (file))
	{
	  image_not_found_error (specified_file);
	  return false;
	}

      Lisp_Object encoded_file = ENCODE_FILE (file);

      /* Try to open the image file.  */
      tiff = TIFFOpen (SSDATA (encoded_file), "r");
      if (tiff == NULL)
	{
	  image_error ("Cannot open `%s'", file);
	  return 0;
	}
    }
  else
    {
      if (!STRINGP (specified_data))
	{
	  image_invalid_data_error (specified_data);
	  return false;
	}

      /* Memory source! */
      memsrc.bytes = SDATA (specified_data);
      memsrc.len = SBYTES (specified_data);
      memsrc.index = 0;

      tiff = TIFFClientOpen ("memory_source", "r", (thandle_t)&memsrc,
			     tiff_read_from_memory,
			     tiff_write_from_memory,
			     tiff_seek_in_memory,
			     tiff_close_memory,
			     tiff_size_of_memory,
			     tiff_mmap_memory,
			     tiff_unmap_memory);

      if (!tiff)
	{
	  image_error ("Cannot open memory source for `%s'", img->spec);
	  return 0;
	}
    }

  image = image_spec_value (img->spec, QCindex, NULL);
  if (FIXNUMP (image))
    {
      EMACS_INT ino = XFIXNAT (image);
      if (! (TYPE_MINIMUM (tdir_t) <= ino && ino <= TYPE_MAXIMUM (tdir_t)
	     && TIFFSetDirectory (tiff, ino)))
	{
	  image_error ("Invalid image number `%s' in image `%s'",
		       image, img->spec);
	  TIFFClose (tiff);
	  return 0;
	}
    }

  /* Get width and height of the image, and allocate a raster buffer
     of width x height 32-bit values.  */
  TIFFGetField (tiff, TIFFTAG_IMAGEWIDTH, &width);
  TIFFGetField (tiff, TIFFTAG_IMAGELENGTH, &height);

  if (!check_image_size (f, width, height))
    {
      image_size_error ();
      TIFFClose (tiff);
      return 0;
    }

  /* Create the X image and pixmap.  */
  if (! (height <= min (PTRDIFF_MAX, SIZE_MAX) / sizeof *buf / width
	 && image_create_x_image_and_pixmap (f, img, width, height, 0,
					     &ximg, 0)))
    {
      TIFFClose (tiff);
      return 0;
    }

  buf = xmalloc (sizeof *buf * width * height);

  rc = TIFFReadRGBAImage (tiff, width, height, buf, 0);

  /* Count the number of images in the file.  */
  for (count = 1; TIFFSetDirectory (tiff, count); count++)
    continue;

  if (count > 1)
    img->lisp_data = Fcons (Qcount,
			    Fcons (make_fixnum (count),
				   img->lisp_data));

  TIFFClose (tiff);
  if (!rc)
    {
      image_error ("Error reading TIFF image `%s'", img->spec);
      xfree (buf);
      return 0;
    }

  /* Initialize the color table.  */
  init_color_table ();

  /* Process the pixel raster.  Origin is in the lower-left corner.  */
  for (y = 0; y < height; ++y)
    {
      UINT32 *row = buf + y * width;

      for (x = 0; x < width; ++x)
	{
	  UINT32 abgr = row[x];
	  int r = TIFFGetR (abgr) << 8;
	  int g = TIFFGetG (abgr) << 8;
	  int b = TIFFGetB (abgr) << 8;
	  PUT_PIXEL (ximg, x, height - 1 - y, lookup_rgb_color (f, r, g, b));
	}
    }

  img->width = width;
  img->height = height;

  /* Maybe fill in the background field while we have ximg handy. */
  if (NILP (image_spec_value (img->spec, QCbackground, NULL)))
    IMAGE_BACKGROUND (img, f, PIX_CONTAINER_TO_CONTEXT (ximg));

  /* Put ximg into the image.  */
  image_put_x_image (f, img, ximg, 0);

  xfree (buf);
  return 1;
}

#endif



/***********************************************************************
				 GIF
 ***********************************************************************/

#if defined (HAVE_GIF)

/* Indices of image specification fields in gif_format, below.  */

enum gif_keyword_index
{
  GIF_TYPE,
  GIF_DATA,
  GIF_FILE,
  GIF_ASCENT,
  GIF_MARGIN,
  GIF_RELIEF,
  GIF_ALGORITHM,
  GIF_HEURISTIC_MASK,
  GIF_MASK,
  GIF_IMAGE,
  GIF_BACKGROUND,
  GIF_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword gif_format[GIF_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversion",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":index",		IMAGE_NON_NEGATIVE_INTEGER_VALUE,	0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0}
};

/* Return true if OBJECT is a valid GIF image specification.  */

static bool
gif_image_p (Lisp_Object object)
{
  struct image_keyword fmt[GIF_LAST];
  memcpy (fmt, gif_format, sizeof fmt);

  if (!parse_image_spec (object, fmt, GIF_LAST, Qgif))
    return 0;

  /* Must specify either the :data or :file keyword.  */
  return fmt[GIF_FILE].count + fmt[GIF_DATA].count == 1;
}

#endif /* HAVE_GIF */

#ifdef HAVE_GIF

#  include <gif_lib.h>

/* Giflib before 4.1.6 didn't define these macros.  */
# ifndef GIFLIB_MAJOR
#  define GIFLIB_MAJOR 4
# endif
# ifndef GIFLIB_MINOR
#  define GIFLIB_MINOR 0
# endif
# ifndef GIFLIB_RELEASE
#  define GIFLIB_RELEASE 0
# endif
/* Giflib before 5.0 didn't define these macros.  */
# if GIFLIB_MAJOR < 5
#  define DISPOSAL_UNSPECIFIED    0    /* No disposal specified.  */
#  define DISPOSE_DO_NOT          1    /* Leave image in place.  */
#  define DISPOSE_BACKGROUND      2    /* Set area too background color.  */
#  define DISPOSE_PREVIOUS        3    /* Restore to previous content.  */
#  define NO_TRANSPARENT_COLOR    -1
# endif

/* GifErrorString is declared to return char const * when GIFLIB_MAJOR
   and GIFLIB_MINOR indicate 5.1 or later.  Do not bother using it in
   earlier releases, where either it returns char * or GIFLIB_MINOR
   may be incorrect.  */
# define HAVE_GIFERRORSTRING (5 < GIFLIB_MAJOR + (1 <= GIFLIB_MINOR))

/* Reading a GIF image from memory
   Based on the PNG memory stuff to a certain extent. */

typedef struct
{
  unsigned char *bytes;
  ptrdiff_t len;
  ptrdiff_t index;
}
gif_memory_source;

/* Make the current memory source available to gif_read_from_memory.
   It's done this way because not all versions of libungif support
   a UserData field in the GifFileType structure.  */
static gif_memory_source *current_gif_memory_src;

static int
gif_read_from_memory (GifFileType *file, GifByteType *buf, int len)
{
  gif_memory_source *src = current_gif_memory_src;

  if (len > src->len - src->index)
    return -1;

  memcpy (buf, src->bytes + src->index, len);
  src->index += len;
  return len;
}

static int
gif_close (GifFileType *gif, int *err)
{
  int retval;

#if GIFLIB_MAJOR + (GIFLIB_MINOR >= 1) > 5
  retval = DGifCloseFile (gif, err);
#else
  retval = DGifCloseFile (gif);
#if GIFLIB_MAJOR >= 5
  if (err)
    *err = gif->Error;
#endif
#endif
  return retval;
}

/* Load GIF image IMG for use on frame F.  Value is true if
   successful.  */

static const int interlace_start[] = {0, 4, 2, 1};
static const int interlace_increment[] = {8, 8, 4, 2};

#define GIF_LOCAL_DESCRIPTOR_EXTENSION 249

/* Release gif_anim_handle resources.  */
static void
gif_destroy (union anim_handle *handle)
{
  struct gif_anim_handle *h = &handle->gif;
  gif_close (h->gif, NULL);
  h->gif = NULL;
  xfree (h->pixmap);
  h->pixmap = NULL;
}

static bool
gif_load (struct frame *f, struct image *img)
{
  int rc, width, height, x, y, i, j;
  ColorMapObject *gif_color_map;
  GifFileType *gif = NULL;
  gif_memory_source memsrc;
  Lisp_Object specified_bg = image_spec_value (img->spec, QCbackground, NULL);
  Lisp_Object specified_file = image_spec_value (img->spec, QCfile, NULL);
  Lisp_Object specified_data = image_spec_value (img->spec, QCdata, NULL);
  unsigned long *pixmap = NULL;
  EMACS_INT idx = -1;
  int gif_err;
  struct anim_cache* cache = NULL;
  struct gif_anim_handle *anim_handle = NULL;
  /* Which sub-image are we to display?  */
  Lisp_Object image_number = image_spec_value (img->spec, QCindex, NULL);
  intmax_t byte_size = 0;

  idx = FIXNUMP (image_number) ? XFIXNAT (image_number) : 0;

  if (!NILP (image_number))
    {
      /* If this is an animated image, create a cache for it.  */
      cache = anim_get_animation_cache (XCDR (img->spec));
      anim_handle = &cache->handle.gif;
      /* We have an old cache entry, so use it.  */
      if (anim_handle->gif)
	{
	  gif = anim_handle->gif;
	  pixmap = anim_handle->pixmap;
	  /* We're out of sync, so start from the beginning.
	     FIXME: Can't we fast-forward like webp_load does when
	     idx > cache->index, instead of restarting?  */
	  if (cache->index != idx - 1)
	    cache->index = -1;
	}
    }

  /* If we don't have a cached entry, read the image.  */
  if (! gif)
    {
      if (NILP (specified_data))
	{
	  Lisp_Object file = image_find_image_file (specified_file);
	  if (!STRINGP (file))
	    {
	      image_not_found_error (specified_file);
	      return false;
	    }

	  Lisp_Object encoded_file = ENCODE_FILE (file);

	  /* Open the GIF file.  */
#if GIFLIB_MAJOR < 5
	  gif = DGifOpenFileName (SSDATA (encoded_file));
#else
	  gif = DGifOpenFileName (SSDATA (encoded_file), &gif_err);
#endif
	  if (gif == NULL)
	    {
#if HAVE_GIFERRORSTRING
	      const char *errstr = GifErrorString (gif_err);
	      if (errstr)
		image_error ("Cannot open `%s': %s", file,
			     build_string (errstr));
	      else
#endif
		image_error ("Cannot open `%s'", file);
	      return false;
	    }

	  /* Get the file size so that we can report it in
	     `image-cache-size'.  */
	  {
	    struct stat st;
	    int fd;

	    fd = emacs_open (SSDATA (encoded_file), O_RDONLY,
			     0);
	    if (!sys_fstat (fd, &st))
	      byte_size = st.st_size;
	    emacs_close (fd);
	  }
	}
      else
	{
	  if (!STRINGP (specified_data))
	    {
	      image_invalid_data_error (specified_data);
	      return false;
	    }

	  /* Read from memory! */
	  current_gif_memory_src = &memsrc;
	  memsrc.bytes = SDATA (specified_data);
	  memsrc.len = SBYTES (specified_data);
	  memsrc.index = 0;
	  byte_size = memsrc.len;

#if GIFLIB_MAJOR < 5
	  gif = DGifOpen (&memsrc, gif_read_from_memory);
#else
	  gif = DGifOpen (&memsrc, gif_read_from_memory, &gif_err);
#endif
	  if (!gif)
	    {
#if HAVE_GIFERRORSTRING
	      const char *errstr = GifErrorString (gif_err);
	      if (errstr)
		image_error ("Cannot open memory source `%s': %s",
			     img->spec, build_string (errstr));
	      else
#endif
		image_error ("Cannot open memory source `%s'", img->spec);
	      return false;
	    }
	}

      /* Before reading entire contents, check the declared image size. */
      if (!check_image_size (f, gif->SWidth, gif->SHeight))
	{
	  image_size_error ();
	  goto gif_error;
	}

      /* Read entire contents.  */
      rc = DGifSlurp (gif);
      if (rc == GIF_ERROR || gif->ImageCount <= 0)
	{
#if HAVE_GIFERRORSTRING
	  const char *errstr = GifErrorString (gif->Error);
	  if (errstr)
	    if (NILP (specified_data))
	      image_error ("Error reading `%s' (%s)", img->spec,
			   build_string (errstr));
	    else
	      image_error ("Error reading GIF data: %s",
			   build_string (errstr));
	  else
#endif
	    if (NILP (specified_data))
	      image_error ("Error reading `%s'", img->spec);
	    else
	      image_error ("Error reading GIF data");
	  goto gif_error;
	}

      width = img->width = gif->SWidth;
      height = img->height = gif->SHeight;

      /* Check that the selected subimages fit.  It's not clear whether
	 the GIF spec requires this, but Emacs can crash if they don't fit.  */
      for (j = 0; j < gif->ImageCount; ++j)
	{
	  struct SavedImage *subimage = gif->SavedImages + j;
	  int subimg_width = subimage->ImageDesc.Width;
	  int subimg_height = subimage->ImageDesc.Height;
	  int subimg_top = subimage->ImageDesc.Top;
	  int subimg_left = subimage->ImageDesc.Left;
	  if (subimg_width < 0
	      || subimg_height < 0
	      || subimg_top < 0
	      || subimg_left < 0
	      || subimg_top + subimg_height > height
	      || subimg_left + subimg_width > width)
	    {
	      image_error ("Subimage does not fit in image");
	      goto gif_error;
	    }
	}
    }
  else
    {
      /* Cached image; set data.  */
      width = img->width = gif->SWidth;
      height = img->height = gif->SHeight;
    }

  if (idx < 0 || idx >= gif->ImageCount)
    {
      image_error ("Invalid image number `%s' in image `%s'",
		   make_fixnum (idx), img->spec);
      goto gif_error;
    }

  /* It's an animated image, so initialize the cache.  */
  if (cache && !anim_handle->gif)
    {
      anim_handle->gif = gif;
      cache->destructor = gif_destroy;
      cache->width = width;
      cache->height = height;
      cache->byte_size = byte_size;
    }

  img->corners[TOP_CORNER] = gif->SavedImages[0].ImageDesc.Top;
  img->corners[LEFT_CORNER] = gif->SavedImages[0].ImageDesc.Left;
  img->corners[BOT_CORNER]
    = img->corners[TOP_CORNER] + gif->SavedImages[0].ImageDesc.Height;
  img->corners[RIGHT_CORNER]
    = img->corners[LEFT_CORNER] + gif->SavedImages[0].ImageDesc.Width;

  if (!check_image_size (f, width, height))
    {
      image_size_error ();
      goto gif_error;
    }

  /* Create the X image and pixmap.  */
  Emacs_Pix_Container ximg;
  if (!image_create_x_image_and_pixmap (f, img, width, height, 0, &ximg, 0))
    goto gif_error;

  /* We construct the (possibly composited animated) image in this
     buffer.  */
  if (!pixmap)
    {
      pixmap = xmalloc (width * height * sizeof (unsigned long));
      if (anim_handle)
	anim_handle->pixmap = pixmap;
    }

  /* Clear the part of the screen image not covered by the image.
     Full animated GIF support requires more here (see the gif89 spec,
     disposal methods).  Let's simply assume that the part not covered
     by a sub-image is in the frame's background color.  */
  unsigned long frame_bg;
  {
    Emacs_Color color;
    image_query_frame_background (f, &color);
    frame_bg = lookup_rgb_color (f, color.red, color.green, color.blue);
  }

  for (y = 0; y < img->corners[TOP_CORNER]; ++y)
    for (x = 0; x < width; ++x)
      *(pixmap + x + y * width) = frame_bg;

  for (y = img->corners[BOT_CORNER]; y < height; ++y)
    for (x = 0; x < width; ++x)
      *(pixmap + x + y * width) = frame_bg;

  for (y = img->corners[TOP_CORNER]; y < img->corners[BOT_CORNER]; ++y)
    {
      for (x = 0; x < img->corners[LEFT_CORNER]; ++x)
	*(pixmap + x + y * width) = frame_bg;
      for (x = img->corners[RIGHT_CORNER]; x < width; ++x)
	*(pixmap + x + y * width) = frame_bg;
    }

  /* Read the GIF image into the X image.   */

  init_color_table ();

  unsigned long bgcolor UNINIT;
  if (STRINGP (specified_bg))
    {
      bgcolor = image_alloc_image_color (f, img, specified_bg,
					 image_face_color (f, FRAME_BACKGROUND_PIXEL (f),
							   true));
      Emacs_Color color = {.pixel = bgcolor};
      image_query_colors (f, &color, 1);
      bgcolor = lookup_rgb_color (f, color.red, color.green, color.blue);
    }

  int start_frame = 0;

  /* We have animation data in the cache.  */
  if (cache && anim_handle->pixmap)
    {
      start_frame = cache->index + 1;
      if (start_frame > idx)
	start_frame = 0;
      cache->index = idx;
    }

  for (j = start_frame; j <= idx; ++j)
    {
      /* We use a local variable `raster' here because RasterBits is a
	 char *, which invites problems with bytes >= 0x80.  */
      struct SavedImage *subimage = gif->SavedImages + j;
      unsigned char *raster = (unsigned char *) subimage->RasterBits;
      int subimg_width = subimage->ImageDesc.Width;
      int subimg_height = subimage->ImageDesc.Height;
      int subimg_top = subimage->ImageDesc.Top;
      int subimg_left = subimage->ImageDesc.Left;

      /* From gif89a spec: 1 = "keep in place", 2 = "restore
	 to background".  Treat any other value like 2.  */
      int disposal = DISPOSAL_UNSPECIFIED;
      int transparency_color_index = NO_TRANSPARENT_COLOR;

#if GIFLIB_MAJOR < 5
      /* Find the Graphic Control Extension block for this sub-image.
	 Extract the disposal method and transparency color.  */
      for (i = 0; i < subimage->ExtensionBlockCount; i++)
	{
	  ExtensionBlock *extblock = subimage->ExtensionBlocks + i;

	  if ((extblock->Function == GIF_LOCAL_DESCRIPTOR_EXTENSION)
	      && extblock->ByteCount == 4
	      && extblock->Bytes[0] & 1)
	    {
	      disposal = (extblock->Bytes[0] >> 2) & 7;
	      transparency_color_index = (unsigned char) extblock->Bytes[3];
	      break;
	    }
	}
#else
      GraphicsControlBlock gcb;
      DGifSavedExtensionToGCB (gif, j, &gcb);
      disposal = gcb.DisposalMode;
      transparency_color_index = gcb.TransparentColor;
#endif

      /* We can't "keep in place" the first subimage.  */
      if (j == 0)
	disposal = DISPOSE_BACKGROUND;

      /* For disposal == 0 (DISPOSAL_UNSPECIFIED), the spec says
	 "No disposal specified.  The decoder is not required to take
	 any action."  In practice, it seems we need to treat this
	 like "keep in place" (DISPOSE_DO_NOT), see e.g.
	 https://upload.wikimedia.org/wikipedia/commons/3/37/Clock.gif */
      if (disposal == DISPOSAL_UNSPECIFIED)
	disposal = DISPOSE_DO_NOT;

      /* This is not quite correct -- the specification is unclear,
	 but I think we're supposed to restore to the frame before the
	 previous frame?  And we don't have that data at this point.
	 But DISPOSE_DO_NOT is less wrong than substituting the
	 background, so do that for now.  */
      if (disposal == DISPOSE_PREVIOUS)
	disposal = DISPOSE_DO_NOT;

      gif_color_map = subimage->ImageDesc.ColorMap;
      if (!gif_color_map)
	gif_color_map = gif->SColorMap;

      /* Allocate subimage colors.  */
      unsigned long pixel_colors[256] = { 0, };

      if (gif_color_map)
	for (i = 0; i < gif_color_map->ColorCount; ++i)
	  {
	    if (transparency_color_index == i)
	      pixel_colors[i] = STRINGP (specified_bg)
		? bgcolor : frame_bg;
	    else
	      {
		int r = gif_color_map->Colors[i].Red << 8;
		int g = gif_color_map->Colors[i].Green << 8;
		int b = gif_color_map->Colors[i].Blue << 8;
		pixel_colors[i] = lookup_rgb_color (f, r, g, b);
	      }
	  }

      /* Apply the pixel values.  */
      if (GIFLIB_MAJOR < 5 && gif->SavedImages[j].ImageDesc.Interlace)
	{
	  int row, pass;

	  for (y = 0, row = interlace_start[0], pass = 0;
	       y < subimg_height;
	       y++, row += interlace_increment[pass])
	    {
	      while (subimg_height <= row)
		row = interlace_start[++pass];

	      for (x = 0; x < subimg_width; x++)
		{
		  int c = raster[y * subimg_width + x];
		  if (transparency_color_index != c || disposal != DISPOSE_DO_NOT)
                    {
		      *(pixmap + x + subimg_left + (y + subimg_top) * width) =
			pixel_colors[c];
		    }
		}
	    }
	}
      else
	{
          for (y = 0; y < subimg_height; ++y)
	    for (x = 0; x < subimg_width; ++x)
	      {
		int c = raster[y * subimg_width + x];
		if (transparency_color_index != c || disposal != DISPOSE_DO_NOT)
                  {
		    *(pixmap + x + subimg_left + (y + subimg_top) * width) =
		      pixel_colors[c];
                  }
	      }
	}
    }

  /* We now have the complete image (possibly composed from a series
     of animated frames) in pixmap.  Put it into ximg.  */
  for (y = 0; y < height; ++y)
    for (x = 0; x < width; ++x)
      PUT_PIXEL (ximg, x, y, *(pixmap + x + y * width));

  /* Save GIF image extension data for `image-metadata'.
     Format is (count IMAGES extension-data (FUNCTION "BYTES" ...)).  */
  img->lisp_data = Qnil;
  if (gif->SavedImages[idx].ExtensionBlockCount > 0)
    {
      int delay = 0;
      ExtensionBlock *ext = gif->SavedImages[idx].ExtensionBlocks;
      for (i = 0; i < gif->SavedImages[idx].ExtensionBlockCount; i++, ext++)
	/* Append (... FUNCTION "BYTES") */
	{
	  img->lisp_data
	    = Fcons (make_fixnum (ext->Function),
		     Fcons (make_unibyte_string ((char *) ext->Bytes,
						 ext->ByteCount),
			    img->lisp_data));
	  if (ext->Function == GIF_LOCAL_DESCRIPTOR_EXTENSION
	      && ext->ByteCount == 4)
	    {
	      delay = ext->Bytes[2] << CHAR_BIT;
	      delay |= ext->Bytes[1];
	    }
	}
      /* FIXME: Expose this via a nicer interface (bug#66221#122).  */
      img->lisp_data = list2 (Qextension_data, img->lisp_data);
      /* We used to return a default delay of 1/15th of a second.
	 Meanwhile browsers have settled on 1/10th of a second.
	 For consistency across image types and to afford user
	 configuration, we now return a non-nil nonnumeric value that
	 image-multi-frame-p turns into image-default-frame-delay.  */
      img->lisp_data
	= Fcons (Qdelay,
		 Fcons (delay ? make_float (delay / 100.0) : Qt,
			img->lisp_data));
    }

  if (gif->ImageCount > 1)
    img->lisp_data = Fcons (Qcount,
			    Fcons (make_fixnum (gif->ImageCount),
				   img->lisp_data));

  if (!cache)
    {
      xfree (pixmap);
      if (gif_close (gif, &gif_err) == GIF_ERROR)
	{
#if HAVE_GIFERRORSTRING
	  char const *error_text = GifErrorString (gif_err);

	  if (error_text)
	    image_error ("Error closing `%s': %s",
			 img->spec, build_string (error_text));
	  else
#endif
	    image_error ("Error closing `%s'", img->spec);
	}
    }

  /* Maybe fill in the background field while we have ximg handy. */
  if (NILP (image_spec_value (img->spec, QCbackground, NULL)))
    IMAGE_BACKGROUND (img, f, PIX_CONTAINER_TO_CONTEXT (ximg));

  /* Put ximg into the image.  */
  image_put_x_image (f, img, ximg, 0);

  return true;

 gif_error:
  xfree (pixmap);
  gif_close (gif, NULL);
  if (anim_handle)
    {
      anim_handle->gif = NULL;
      anim_handle->pixmap = NULL;
    }
  return false;
}

#endif /* HAVE_GIF */


#ifdef HAVE_WEBP


/***********************************************************************
				 WebP
 ***********************************************************************/

#include "webp/decode.h"
#include "webp/demux.h"

/* Indices of image specification fields in webp_format, below.  */

enum webp_keyword_index
{
  WEBP_TYPE,
  WEBP_DATA,
  WEBP_FILE,
  WEBP_ASCENT,
  WEBP_MARGIN,
  WEBP_RELIEF,
  WEBP_ALGORITHM,
  WEBP_HEURISTIC_MASK,
  WEBP_MASK,
  WEBP_INDEX,
  WEBP_BACKGROUND,
  WEBP_LAST
};

/* Vector of image_keyword structures describing the format
   of valid user-defined image specifications.  */

static const struct image_keyword webp_format[WEBP_LAST] =
{
  {":type",		IMAGE_SYMBOL_VALUE,			1},
  {":data",		IMAGE_STRING_VALUE,			0},
  {":file",		IMAGE_STRING_VALUE,			0},
  {":ascent",		IMAGE_ASCENT_VALUE,			0},
  {":margin",		IMAGE_NON_NEGATIVE_INTEGER_VALUE_OR_PAIR, 0},
  {":relief",		IMAGE_INTEGER_VALUE,			0},
  {":conversion",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":heuristic-mask",	IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":mask",		IMAGE_DONT_CHECK_VALUE_TYPE,		0},
  {":index",		IMAGE_NON_NEGATIVE_INTEGER_VALUE,	0},
  {":background",	IMAGE_STRING_OR_NIL_VALUE,		0}
};

/* Return true if OBJECT is a valid WebP image specification.  */

static bool
webp_image_p (Lisp_Object object)
{
  struct image_keyword fmt[WEBP_LAST];
  memcpy (fmt, webp_format, sizeof fmt);

  if (!parse_image_spec (object, fmt, WEBP_LAST, Qwebp))
    return false;

  /* Must specify either the :data or :file keyword.  */
  return fmt[WEBP_FILE].count + fmt[WEBP_DATA].count == 1;
}

/* Release webp_anim_handle resources.  */
static void
webp_destroy (union anim_handle *handle)
{
  struct webp_anim_handle *h = &handle->webp;
  WebPAnimDecoderDelete (h->dec);
  h->dec = NULL;
  xfree (h->contents);
  h->contents = NULL;
  h->timestamp = 0;
}

/* Load WebP image IMG for use on frame F.  Value is true if
   successful.  */

static bool
webp_load (struct frame *f, struct image *img)
{
  /* Return value.  */
  bool success = false;
  /* Owned copies and borrowed views of input WebP bitstream data and
     decoded image/frame, respectively.  IOW, contents_cpy and
     decoded_cpy must always be freed, and contents and decoded must
     never be freed.  */
  uint8_t *contents_cpy = NULL;
  uint8_t const *contents = NULL;
  uint8_t *decoded_cpy = NULL;
  uint8_t *decoded = NULL;

  /* Non-nil :index suggests the image is animated; check the cache.  */
  Lisp_Object image_number = image_spec_value (img->spec, QCindex, NULL);
  struct anim_cache *cache = (NILP (image_number) ? NULL
			      : anim_get_animation_cache (XCDR (img->spec)));
  struct webp_anim_handle *anim_handle = cache ? &cache->handle.webp : NULL;

  /* Image spec inputs.  */
  Lisp_Object specified_data = Qnil;
  Lisp_Object specified_file = Qnil;
  /* Size of WebP contents.  */
  ptrdiff_t size = 0;
  /* WebP features parsed from bitstream headers.  */
  WebPBitstreamFeatures features = { 0 };

  if (! (anim_handle && anim_handle->dec))
    /* If there is no cache entry, read in image contents.  */
    {
      specified_data = image_spec_value (img->spec, QCdata, NULL);
      if (NILP (specified_data))
	{
	  /* Open the WebP file.  */
	  specified_file = image_spec_value (img->spec, QCfile, NULL);
	  contents_cpy = (uint8_t *) slurp_image (specified_file,
						  &size, "WebP");
	  if (!contents_cpy)
	    goto cleanup;
	  contents = contents_cpy;
	}
      else if (STRINGP (specified_data))
	{
	  contents = SDATA (specified_data);
	  size = SBYTES (specified_data);
	}
      else
	{
	  image_invalid_data_error (specified_data);
	  goto cleanup;
	}

      /* Get WebP features.  This can return various error codes while
	 validating WebP headers, but we (currently) only distinguish
	 success.  */
      if (WebPGetFeatures (contents, size, &features) != VP8_STATUS_OK)
	{
	  image_error (NILP (specified_data)
		       ? "Error parsing WebP headers from file: `%s'"
		       : "Error parsing WebP headers from image data",
		       specified_file);
	  goto cleanup;
	}
    }

  /* Dimensions of still image or animation frame.  */
  int width = -1;
  int height = -1;
  /* Number of animation frames.  */
  int frames = -1;
  /* Current animation frame's duration in ms.  */
  int duration = -1;

  if ((anim_handle && anim_handle->dec) || features.has_animation)
    /* Animated image.  */
    {
      if (!cache)
	/* If the lookup was initially skipped due to the absence of an
	   :index, do it now.  */
	{
	  cache = anim_get_animation_cache (XCDR (img->spec));
	  anim_handle = &cache->handle.webp;
	}

      if (anim_handle->dec)
	/* If WebPGetFeatures was skipped, get the already parsed
	   features from the cached decoder.  */
	{
	  WebPDemuxer const *dmux
	    = WebPAnimDecoderGetDemuxer (anim_handle->dec);
	  uint32_t const flags = WebPDemuxGetI (dmux, WEBP_FF_FORMAT_FLAGS);
	  features.has_alpha = !!(flags & ALPHA_FLAG);
	  features.has_animation = !!(flags & ANIMATION_FLAG);
	}
      else
	/* If there was no decoder in the cache, create one now.  */
	{
	  /* If the data is from a Lisp string, copy it over so that it
	     doesn't get garbage-collected.  If it's fresh from a file,
	     then another copy isn't needed to keep it alive.  Either
	     way, ownership transfers to the anim cache which frees
	     memory during pruning.  */
	  anim_handle->contents = (STRINGP (specified_data)
				   ? (uint8_t *) xlispstrdup (specified_data)
				   : contents_cpy);
	  contents_cpy = NULL;
	  contents = anim_handle->contents;
	  cache->destructor = webp_destroy;

	  /* The WebPData docs can be interpreted as requiring it be
	     allocated, initialized, and cleared via its dedicated API.
	     However that seems to apply mostly to the mux API that we
	     don't use; the demux API we use treats WebPData as
	     read-only POD, so this should be fine.  */
	  WebPData const webp_data = { .bytes = contents, .size = size };
	  /* We could ask for multithreaded decoding here.  */
	  anim_handle->dec = WebPAnimDecoderNew (&webp_data, NULL);
	  if (!anim_handle->dec)
	    {
	      image_error (NILP (specified_data)
			   ? "Error parsing WebP file: `%s'"
			   : "Error parsing WebP image data",
			   specified_file);
	      goto cleanup;
	    }

	  /* Get the width/height of the total image.  */
	  WebPAnimInfo info;
	  if (!WebPAnimDecoderGetInfo (anim_handle->dec, &info))
	    {
	      image_error (NILP (specified_data)
			   ? ("Error getting global animation info "
			      "from WebP file: `%s'")
			   : ("Error getting global animation info "
			      "from WebP image data"),
			   specified_file);
	      goto cleanup;
	    }

	  /* Other libwebp[demux] APIs (and WebPAnimInfo internally)
	     store these values as int, so this should be safe.  */
	  cache->width = info.canvas_width;
	  cache->height = info.canvas_height;
	  cache->frames = info.frame_count;
	  /* This is used just for reporting by `image-cache-size'.  */
	  cache->byte_size = size;
	}

      width = cache->width;
      height = cache->height;
      frames = cache->frames;

      /* Desired frame number.  */
      EMACS_INT idx = (FIXNUMP (image_number)
		       ? min (XFIXNAT (image_number), frames) : 0);
      if (cache->index >= idx)
	/* The decoder cannot rewind (nor be queried for the last
	   frame's decoded pixels and timestamp), so restart from
	   the first frame.  We could avoid restarting when
	   cache->index == idx by adding more fields to
	   webp_anim_handle, but it may not be worth it.  */
	{
	  WebPAnimDecoderReset (anim_handle->dec);
	  anim_handle->timestamp = 0;
	  cache->index = -1;
	}

      /* Decode until desired frame number.  */
      for (;
	   (cache->index < idx
	    && WebPAnimDecoderHasMoreFrames (anim_handle->dec));
	   cache->index++)
	{
	  int timestamp;
	  if (!WebPAnimDecoderGetNext (anim_handle->dec, &decoded, &timestamp))
	    {
	      image_error (NILP (specified_data)
			   ? "Error decoding frame #%d from WebP file: `%s'"
			   : "Error decoding frame #%d from WebP image data",
			   make_int (cache->index + 1), specified_file);
	      goto cleanup;
	    }
	  eassert (anim_handle->timestamp >= 0);
	  eassert (timestamp >= anim_handle->timestamp);
	  duration = timestamp - anim_handle->timestamp;
	  anim_handle->timestamp = timestamp;
	}
    }
  else
    /* Non-animated image.  */
    {
      /* Could performance be improved by using the 'advanced'
	 WebPDecoderConfig API to request scaling/cropping as
	 appropriate for Emacs frame and image dimensions,
	 similarly to the SVG code?  */
      if (features.has_alpha)
	/* Linear [r0, g0, b0, a0, r1, g1, b1, a1, ...] order.  */
	decoded_cpy = WebPDecodeRGBA (contents, size, &width, &height);
      else
	/* Linear [r0, g0, b0, r1, g1, b1, ...] order.  */
	decoded_cpy = WebPDecodeRGB (contents, size, &width, &height);
      decoded = decoded_cpy;
    }

  if (!decoded)
    {
      image_error (NILP (specified_data)
		   ? "Error decoding WebP file: `%s'"
		   : "Error decoding WebP image data",
		   specified_file);
      goto cleanup;
    }

  if (!(width <= INT_MAX && height <= INT_MAX
	&& check_image_size (f, width, height)))
    {
      image_size_error ();
      goto cleanup;
    }

  /* Create the x image and pixmap.  */
  Emacs_Pix_Container ximg;
  if (!image_create_x_image_and_pixmap (f, img, width, height, 0, &ximg, false))
    goto cleanup;

  /* The terminal displays the alpha channel, so keep it in a mask
     unless the user specified `:background', in which case blend the
     image with that color.  */
  bool has_alpha = features.has_alpha || features.has_animation;
  Lisp_Object specified_bg = image_spec_value (img->spec, QCbackground, NULL);
  Emacs_Color bg_color;
  bool blend = (has_alpha && STRINGP (specified_bg)
		&& image_defined_color (f, SSDATA (specified_bg), &bg_color));
  if (blend)
    {
      bg_color.red   >>= 8;
      bg_color.green >>= 8;
      bg_color.blue  >>= 8;
    }

  Emacs_Pix_Container mask_img = NULL;
  if (has_alpha && !blend
      && !image_create_x_image_and_pixmap (f, img, width, height, 1,
					   &mask_img, true))
    {
      image_destroy_x_image (ximg);
      image_clear_image_1 (f, img, CLEAR_IMAGE_PIXMAP);
      goto cleanup;
    }

  /* Fill the X image from WebP data.  */

  init_color_table ();

  img->corners[TOP_CORNER] = 0;
  img->corners[LEFT_CORNER] = 0;
  img->corners[BOT_CORNER]
    = img->corners[TOP_CORNER] + height;
  img->corners[RIGHT_CORNER]
    = img->corners[LEFT_CORNER] + width;

  uint8_t const *p = decoded;
  for (int y = 0; y < height; ++y)
    {
      for (int x = 0; x < width; ++x)
	{
	  int r, g, b;
	  /* The WebP alpha channel allows 256 levels of partial
	     transparency.  */
	  if (blend)
	    {
	      float a = (float) p[3] / UINT8_MAX;
	      r = (int)(a * p[0] + (1 - a) * bg_color.red)   << 8;
	      g = (int)(a * p[1] + (1 - a) * bg_color.green) << 8;
	      b = (int)(a * p[2] + (1 - a) * bg_color.blue)  << 8;
	      p += 4;
	    }
	  else if (has_alpha)
	    {
	      r = p[0] << 8;
	      g = p[1] << 8;
	      b = p[2] << 8;
	      PUT_PIXEL (mask_img, x, y, p[3]);
	      p += 4;
	    }
	  else
	    {
	      r = *p++ << 8;
	      g = *p++ << 8;
	      b = *p++ << 8;
	    }
	  PUT_PIXEL (ximg, x, y, lookup_rgb_color (f, r, g, b));
	}
    }

  /* Put ximg into the image.  */
  image_put_x_image (f, img, ximg, 0);
  if (mask_img)
    image_put_x_image (f, img, mask_img, 1);

  img->width = width;
  img->height = height;

  if (features.has_animation)
    /* Return animation metadata.  */
    {
      eassert (frames > 0);
      eassert (duration >= 0);
      img->lisp_data = Fcons (Qcount,
			      Fcons (make_fixnum (frames),
				     img->lisp_data));
      /* WebP spec: interpretation of no/small frame duration is
	 implementation-defined.  In practice browsers and libwebp tools
	 map small durations to 100ms to protect against annoying
	 images.  For consistency across image types and user
	 configurability, we return a non-nil nonnumeric value that
	 image-multi-frame-p turns into image-default-frame-delay.  */
      img->lisp_data
	= Fcons (Qdelay,
		 Fcons (duration ? make_float (duration / 1000.0) : Qt,
			img->lisp_data));
    }

  success = true;
 cleanup:
  WebPFree (decoded_cpy);
  xfree (contents_cpy);
  return success;
}

#endif /* HAVE_WEBP */

/***********************************************************************
				 SVG
 ***********************************************************************/

/***********************************************************************
				Ghostscript
 ***********************************************************************/

/***********************************************************************
				Tests
 ***********************************************************************/
DEFUN ("imagep", Fimagep, Simagep, 1, 1, 0,
       doc: /* Value is non-nil if SPEC is a valid image specification.  */)
  (Lisp_Object spec)
{
  return valid_image_p (spec) ? Qt : Qnil;
}

#ifdef GLYPH_DEBUG

DEFUN ("lookup-image", Flookup_image, Slookup_image, 1, 1, 0,
       doc: /* */)
  (Lisp_Object spec)
{
  ptrdiff_t id = -1;

  if (valid_image_p (spec))
    id = lookup_image (SELECTED_FRAME (), spec, -1);

  debug_print (spec);
  return make_fixnum (id);
}

#endif /* GLYPH_DEBUG */


/***********************************************************************
			    Initialization
 ***********************************************************************/

DEFUN ("image-transforms-p", Fimage_transforms_p, Simage_transforms_p, 0, 1, 0,
       doc: /* Test whether FRAME supports image transformation.
Return list of capabilities if FRAME supports native transforms, nil otherwise.
FRAME defaults to the selected frame.
The list of capabilities can include one or more of the following:

 - the symbol `scale' if FRAME supports image scaling
 - the symbol `rotate90' if FRAME supports image rotation only by angles
    that are integral multiples of 90 degrees.  */)
     (Lisp_Object frame)
{
  struct frame *f = decode_live_frame (frame);
  if (FRAME_TERMCAP_P (f))
    {
      return list2 (Qscale, Qrotate90);
    }

  return Qnil;
}

DEFUN ("image-cache-size", Fimage_cache_size, Simage_cache_size, 0, 0, 0,
       doc: /* Return the size of the image cache.  */)
  (void)
{
  Lisp_Object tail, frame;
  intmax_t total = 0;

  FOR_EACH_FRAME (tail, frame)
    if (FRAME_TERMCAP_P (XFRAME (frame)))
      total += image_frame_cache_size (XFRAME (frame));

#if defined (HAVE_WEBP) || defined (HAVE_GIF)
  struct anim_cache *pcache = anim_cache;
  while (pcache)
    {
      total += pcache->byte_size;
      pcache = pcache->next;
    }
#endif

  return make_int (total);
}


DEFUN ("init-image-library", Finit_image_library, Sinit_image_library, 1, 1, 0,
       doc: /* Initialize image library implementing image type TYPE.
Return t if TYPE is a supported image type.

If image libraries are loaded dynamically (currently the case only on
MS-Windows), load the library for TYPE if it is not yet loaded, using
the library file(s) specified by `dynamic-library-alist'.  */)
  (Lisp_Object type)
{
  return lookup_image_type (type) ? Qt : Qnil;
}

static bool
initialize_image_type (struct image_type const *type)
{
  return true;
}

/* Array of supported image types.  */

static struct image_type const image_types[] =
{
#if defined HAVE_PNG
 { SYMBOL_INDEX (Qpng), png_image_p, png_load, image_clear_image,
   IMAGE_TYPE_INIT (init_png_functions) },
#endif
#if defined HAVE_GIF
 { SYMBOL_INDEX (Qgif), gif_image_p, gif_load, image_clear_image,
   IMAGE_TYPE_INIT (init_gif_functions) },
#endif
#if defined HAVE_TIFF
 { SYMBOL_INDEX (Qtiff), tiff_image_p, tiff_load, image_clear_image,
   IMAGE_TYPE_INIT (init_tiff_functions) },
#endif
#if defined HAVE_JPEG
 { SYMBOL_INDEX (Qjpeg), jpeg_image_p, jpeg_load, image_clear_image,
   IMAGE_TYPE_INIT (init_jpeg_functions) },
#endif
 { SYMBOL_INDEX (Qxpm), xpm_image_p, xpm_load, image_clear_image,
   IMAGE_TYPE_INIT (init_xpm_functions) },
#if defined HAVE_WEBP
 { SYMBOL_INDEX (Qwebp), webp_image_p, webp_load, image_clear_image,
   IMAGE_TYPE_INIT (init_webp_functions) },
#endif
 { SYMBOL_INDEX (Qxbm), xbm_image_p, xbm_load, image_clear_image },
 { SYMBOL_INDEX (Qpbm), pbm_image_p, pbm_load, image_clear_image },
 { SYMBOL_INDEX (Qcanvas), canvas_image_p, canvas_load, image_clear_image },
};

/* Look up image TYPE, and return a pointer to its image_type structure.
   Return a null pointer if TYPE is not a known image type.  */

static struct image_type const *
lookup_image_type (Lisp_Object type)
{

  for (int i = 0; i < countof (image_types); i++)
    {
      struct image_type const *r = &image_types[i];
      if (EQ (type, builtin_lisp_symbol (r->type)))
	return initialize_image_type (r) ? r : NULL;
    }
  return NULL;
}

/* Prune old entries from the animation cache.
   If CLEAR, remove all animation cache entries.  */
void
image_prune_animation_caches (bool clear)
{
  /* FIXME: Consolidate these animation cache implementations.  */
#if defined (HAVE_WEBP) || defined (HAVE_GIF)
  anim_prune_animation_cache (clear? Qt: Qnil);
#endif
}

void
syms_of_image (void)
{
  /* Must be defined now because we're going to update it below, while
     defining the supported image types.  */
  DEFVAR_LISP ("image-types", Vimage_types,
    doc: /* List of potentially supported image types.
Each element of the list is a symbol for an image type, like `jpeg' or `png'.
To check whether it is really supported, use `image-type-available-p'.  */);
  Vimage_types = Qnil;

  DEFVAR_LISP ("max-image-size", Vmax_image_size,
    doc: /* Maximum size of images.
Emacs will not load an image into memory if its pixel width or
pixel height exceeds this limit.

If the value is an integer, it directly specifies the maximum
image height and width, measured in pixels.  If it is a floating
point number, it specifies the maximum image height and width
as a ratio to the frame height and width.  If the value is
non-numeric, there is no explicit limit on the size of images.  */);
  Vmax_image_size = make_float (MAX_IMAGE_SIZE);

  /* Other symbols.  */
  DEFSYM (Qcount, "count");
  DEFSYM (Qextension_data, "extension-data");
  DEFSYM (Qdelay, "delay");
  DEFSYM (Qauto, "auto");

  /* Keywords.  */
  DEFSYM (QCascent, ":ascent");
  DEFSYM (QCmargin, ":margin");
  DEFSYM (QCrelief, ":relief");
  DEFSYM (QCconversion, ":conversion");
  DEFSYM (QCcolor_symbols, ":color-symbols");
  DEFSYM (QCheuristic_mask, ":heuristic-mask");
  DEFSYM (QCindex, ":index");
  DEFSYM (QCcrop, ":crop");
  DEFSYM (QCrotation, ":rotation");
  DEFSYM (QCmatrix, ":matrix");
  DEFSYM (QCscale, ":scale");
  DEFSYM (QCtransform_smoothing, ":transform-smoothing");
  DEFSYM (QCcolor_adjustment, ":color-adjustment");
  DEFSYM (QCmask, ":mask");
  DEFSYM (QCflip, ":flip");

  /* Other symbols.  */
  DEFSYM (Qlaplace, "laplace");
  DEFSYM (Qemboss, "emboss");
  DEFSYM (Qedge_detection, "edge-detection");
  DEFSYM (Qheuristic, "heuristic");

  DEFSYM (Qpostscript, "postscript");
  DEFSYM (QCmax_width, ":max-width");
  DEFSYM (QCmax_height, ":max-height");

  DEFSYM (Qem, "em");
  DEFSYM (Qch, "ch");
  DEFSYM (Qcw, "cw");

  DEFSYM (Qscale, "scale");
  DEFSYM (Qrotate, "rotate");
  DEFSYM (Qrotate90, "rotate90");
  DEFSYM (Qcrop, "crop");

  DEFSYM (Qcanvas, "canvas");
  add_image_type (Qcanvas);

  canvas_map = make_hash_table (&hashtest_eq, DEFAULT_HASH_SIZE, Weak_Key);
  staticpro (&canvas_map);
  defsubr (&Scanvas_refresh);

  DEFSYM (Qpbm, "pbm");
  add_image_type (Qpbm);

  DEFSYM (Qxbm, "xbm");
  add_image_type (Qxbm);

  DEFSYM (Qxpm, "xpm");
  add_image_type (Qxpm);

#ifdef HAVE_JPEG
  DEFSYM (Qjpeg, "jpeg");
  add_image_type (Qjpeg);
#endif

#ifdef HAVE_TIFF
  DEFSYM (Qtiff, "tiff");
  add_image_type (Qtiff);
#endif

#ifdef HAVE_GIF
  DEFSYM (Qgif, "gif");
  add_image_type (Qgif);
#endif

#ifdef HAVE_PNG
  DEFSYM (Qpng, "png");
  add_image_type (Qpng);
#endif

#ifdef HAVE_WEBP
  DEFSYM (Qwebp, "webp");
  DEFSYM (Qwebpdemux, "webpdemux");
  add_image_type (Qwebp);
#endif

  defsubr (&Sinit_image_library);
  defsubr (&Sclear_image_cache);
  defsubr (&Simage_flush);
  defsubr (&Simage_size);
  defsubr (&Simage_mask_p);
  defsubr (&Simage_metadata);
  defsubr (&Simage_cache_size);
  defsubr (&Simagep);

#ifdef GLYPH_DEBUG
  defsubr (&Slookup_image);
#endif

  DEFSYM (QCanimate_buffer, ":animate-buffer");
  DEFSYM (QCanimate_tardiness, ":animate-tardiness");
  DEFSYM (QCanimate_position, ":animate-position");

  defsubr (&Simage_transforms_p);

  DEFVAR_BOOL ("cross-disabled-images", cross_disabled_images,
    doc: /* Non-nil means always draw a cross over disabled images.
Disabled images are those having a `:conversion disabled' property.
A cross is always drawn on black & white displays.  */);
  cross_disabled_images = 0;

  DEFVAR_LISP ("x-bitmap-file-path", Vx_bitmap_file_path,
    doc: /* List of additional directories to search for image files.  */);
  Vx_bitmap_file_path = Qnil;

  DEFVAR_LISP ("image-cache-eviction-delay", Vimage_cache_eviction_delay,
    doc: /* Maximum time after which images are removed from the cache.
When an image has not been displayed this many seconds, Emacs
automatically removes it from the image cache.  If the cache contains
a large number of images, the actual eviction time may be shorter.
The value can also be nil, meaning the cache is never cleared.

The function `clear-image-cache' disregards this variable.  */);
  Vimage_cache_eviction_delay = make_fixnum (300);

  DEFVAR_LISP ("image-scaling-factor", Vimage_scaling_factor,
    doc: /* When displaying images, apply this scaling factor before displaying.
This is not supported for all image types, and is mostly useful
when you have a high-resolution monitor.
The value is either a floating point number (where numbers higher
than 1 means to increase the size and lower means to shrink the
size), or the symbol `auto', which will compute a scaling factor
based on the font pixel size.  */);
  Vimage_scaling_factor = Qauto;

}
