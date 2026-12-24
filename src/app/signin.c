#include "app/signin.h"
#include "ui/qrview.h"
#include "util/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SERVICE    0
#define FIELD_IDENTIFIER 1
#define FIELD_PASSWORD   2
#define ROW_SHOW_PASSWORD 3
#define ROW_SUBMIT       4
#define ROW_OAUTH        5

typedef struct {
   const char *label;
   const char *placeholder;
   bool masked;
} field_def;

static const field_def FIELDS[] = {
   { "Service / OAuth node", "https://auth.example", false },
   { "Handle or email",      "you.bsky.social",      false },
   { "App password (legacy, optional)", "xxxx-xxxx-xxxx-xxxx", true },
};

static char *
field_buffer(cobalt_signin *s, int index, size_t *out_capacity)
{
   switch (index) {
      case FIELD_SERVICE:
         *out_capacity = sizeof(s->service);
         return s->service;
      case FIELD_IDENTIFIER:
         *out_capacity = sizeof(s->identifier);
         return s->identifier;
      case FIELD_PASSWORD:
         *out_capacity = sizeof(s->password);
         return s->password;
      default:
         *out_capacity = 0;
         return NULL;
   }
}

void
cobalt_signin_init(cobalt_signin *s)
{
   if (!s) {
      return;
   }
   memset(s, 0, sizeof(*s));
   s->editing = -1;
   /* Start on the identifier: the server field is prefilled for almost
    * everyone, and making people step past it every time is friction for no
    * reason. */
   s->focus = FIELD_IDENTIFIER;
}

void
cobalt_signin_clear_password(cobalt_signin *s)
{
   if (!s) {
      return;
   }
   /* Through a volatile pointer so the compiler cannot drop the store as dead.
    * The keyboard may still point at this buffer, which is fine — it is
    * re-opened against it on the next edit. */
   volatile char *p = s->password;
   for (size_t i = 0; i < sizeof(s->password); i++) {
      p[i] = '\0';
   }
   /* Leaving the screen hides the password again, so the next visit starts masked. */
   s->show_password = false;
}

void
cobalt_signin_set_status(cobalt_signin *s, const char *message, bool is_error)
{
   if (!s) {
      return;
   }
   snprintf(s->status, sizeof(s->status), "%s", message ? message : "");
   s->status_is_error = is_error;
}

const char *
cobalt_signin_handle(const char *identifier, const char **why)
{
   const char *reason = NULL;
   const char *handle = identifier ? identifier : "";
   if (handle[0] == '@') {
      handle++;
   }
   if (handle[0] == '\0') {
      reason = "Enter your handle.";
   } else if (strncmp(handle, "did:", 4) == 0) {
      reason = "Enter your handle, not a DID.";
   } else if (strchr(handle, '@')) {
      reason = "Enter your handle, not an email address.";
   }
   if (why) {
      *why = reason;
   }
   return reason ? NULL : handle;
}

/* --- input --- */

static void
begin_edit(cobalt_signin *s, int field)
{
   size_t capacity = 0;
   char *buffer = field_buffer(s, field, &capacity);
   if (!buffer) {
      return;
   }

   s->editing = field;
   /* The editor masks the app password unless the user has asked to see it. */
   const bool masked = FIELDS[field].masked && !s->show_password;
   cobalt_keyboard_open(&s->kb, buffer, capacity, masked, false);
   COBALT_LOGD("signin: editing field %d", field);
}

static void
close_code_keyboard(cobalt_signin *s)
{
   s->typing_code = false;
   volatile char *p = s->typed_code;
   for (size_t i = 0; i < sizeof(s->typed_code); i++) {
      p[i] = '\0';
   }
}

/* Input while an OAuth sign-in waits for approval: cancel, or type the code. */
static void
update_waiting(cobalt_signin *s, const cobalt_input *in)
{
   if (s->typing_code) {
      switch (cobalt_keyboard_update(&s->kb, in)) {
         case COBALT_KB_ACCEPTED:
            cobalt_session_submit_code(s->typed_code);
            close_code_keyboard(s);
            break;
         case COBALT_KB_CANCELLED:
            close_code_keyboard(s);
            break;
         case COBALT_KB_IDLE:
         default:
            break;
      }
      return;
   }

   const bool tapped = s->wait_hit_valid && in->touch_ended;
   if (cobalt_input_pressed(in, COBALT_BTN_BACK) ||
       (tapped && cobalt_input_tapped(in, &s->cancel_hit))) {
      cobalt_session_cancel_sign_in();
      return;
   }
   /* Only the console flow takes a typed code, and only once there is a
    * request for it to answer. */
   if (cobalt_session_code_entry() && cobalt_session_pair_url()[0] &&
       (cobalt_input_pressed(in, COBALT_BTN_ALT_X) ||
        (tapped && cobalt_input_tapped(in, &s->code_hit)))) {
      s->typing_code = true;
      cobalt_keyboard_open(&s->kb, s->typed_code, sizeof(s->typed_code), false, false);
   }
}

cobalt_signin_action
cobalt_signin_update(cobalt_signin *s, const cobalt_input *in)
{
   if (!s || !in) {
      return COBALT_SIGNIN_STAY;
   }

   /* A request is in flight: the screen is showing progress, and letting the
    * user edit fields that have already been handed to the worker would only
    * mislead them about what is being sent. */
   if (cobalt_session_busy()) {
      if (cobalt_session_signing_in_with_oauth()) {
         update_waiting(s, in);
      } else if (s->typing_code) {
         /* Approval arrived while the code was being typed. */
         close_code_keyboard(s);
      }
      return COBALT_SIGNIN_STAY;
   }
   /* The wait ended under the keyboard. */
   if (s->typing_code) {
      close_code_keyboard(s);
   }
   s->wait_hit_valid = false;

   if (s->editing >= 0) {
      switch (cobalt_keyboard_update(&s->kb, in)) {
         case COBALT_KB_ACCEPTED:
            COBALT_LOGD("signin: field %d committed", s->editing);
            s->editing = -1;
            break;
         case COBALT_KB_CANCELLED:
            /* The buffer was edited in place, so cancelling keeps what was
             * typed rather than reverting. Backspace is on B for corrections;
             * a revert would need a snapshot per field for little gain. */
            s->editing = -1;
            break;
         case COBALT_KB_IDLE:
         default:
            break;
      }
      return COBALT_SIGNIN_STAY;
   }

   const int buttons = cobalt_session_oauth_direct_available() ? COBALT_SIGNIN_BUTTONS
                                                              : COBALT_SIGNIN_ROWS;
   if (cobalt_input_pressed(in, COBALT_BTN_DOWN)) {
      s->focus = (s->focus + 1) % buttons;
   }
   if (cobalt_input_pressed(in, COBALT_BTN_UP)) {
      s->focus = (s->focus + buttons - 1) % buttons;
   }
   /* The two buttons sit side by side. */
   if (buttons > ROW_OAUTH && s->focus >= ROW_SUBMIT &&
       (cobalt_input_pressed(in, COBALT_BTN_LEFT) ||
        cobalt_input_pressed(in, COBALT_BTN_RIGHT))) {
      s->focus = s->focus == ROW_SUBMIT ? ROW_OAUTH : ROW_SUBMIT;
   }

   if (cobalt_input_pressed(in, COBALT_BTN_BACK)) {
      return COBALT_SIGNIN_BACK;
   }

   int activated = -1;
   if (cobalt_input_pressed(in, COBALT_BTN_CONFIRM)) {
      activated = s->focus;
   } else if (s->hit_valid && in->touch_ended) {
      for (int i = 0; i < buttons; i++) {
         if (cobalt_input_tapped(in, &s->hit[i])) {
            s->focus = i;
            activated = i;
            break;
         }
      }
   }

   if (activated < 0) {
      return COBALT_SIGNIN_STAY;
   }

   if (activated == ROW_SHOW_PASSWORD) {
      s->show_password = !s->show_password;
      return COBALT_SIGNIN_STAY;
   }

   if (activated == ROW_OAUTH) {
      const char *why = NULL;
      if (!cobalt_signin_handle(s->identifier, &why)) {
         cobalt_signin_set_status(s, why, true);
         s->focus = FIELD_IDENTIFIER;
         return COBALT_SIGNIN_STAY;
      }
      return COBALT_SIGNIN_OAUTH;
   }

   if (activated != ROW_SUBMIT) {
      begin_edit(s, activated);
      return COBALT_SIGNIN_STAY;
   }

   if (s->identifier[0] == '\0') {
      cobalt_signin_set_status(s, "Enter the handle or email for the account.", true);
      s->focus = FIELD_IDENTIFIER;
      return COBALT_SIGNIN_STAY;
   }
   /*
    * An empty password deliberately selects browser OAuth. The service field
    * is then the hosted Wolfram OAuth node URL. Keeping the app-password path
    * available makes direct PDS sign-in and older self-hosted setups continue
    * to work without a second screen.
    */
   return COBALT_SIGNIN_SUBMIT;
}

/* --- drawing --- */

/* What a field shows when it has no value yet. */
static const char *
field_display(const cobalt_signin *s, int index, char *scratch, size_t scratch_size)
{
   size_t capacity = 0;
   const char *value = field_buffer((cobalt_signin *) s, index, &capacity);

   if (!value || value[0] == '\0') {
      return FIELDS[index].placeholder;
   }

   if (!FIELDS[index].masked) {
      return value;
   }

   /* Hidden unless the user has turned on the show-password toggle. The TV is
    * a shared screen and this app is used in a living room, so the default
    * stays masked. */
   if (s->show_password) {
      return value;
   }
   size_t chars = strlen(value);
   if (chars > scratch_size - 1) {
      chars = scratch_size - 1;
   }
   memset(scratch, '*', chars);
   scratch[chars] = '\0';
   return scratch;
}

static void
draw_status(const cobalt_signin *s, cobalt_render *r, int y)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);

   if (cobalt_session_busy()) {
      cobalt_draw_text(r, COBALT_FONT_BODY, "Signing in...", m->pad_edge, y,
                       COBALT_COLOUR_TEXT_DIM);
      return;
   }

   if (s->status[0] == '\0') {
      return;
   }

   SDL_Color colour = s->status_is_error ? COBALT_COLOUR_ERROR : COBALT_COLOUR_TEXT;
   cobalt_draw_text_wrapped(r, COBALT_FONT_CAPTION, s->status,
                            m->pad_edge, y, m->width - 2 * m->pad_edge, 2, colour);
}

/* The whole-screen single-field view used while the keyboard is up. */
static void
draw_editing(cobalt_signin *s, cobalt_render *r, cobalt_surface_id surface)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);
   const int field = s->editing;
   const char *label = s->typing_code ? "Code" : FIELDS[field].label;

   cobalt_draw_page_title(r, label,
                          !s->typing_code && field == FIELD_PASSWORD
                             ? "App password, not your account password"
                             : "A / touch: type     B: backspace");

   /* Split play: the keys are on the GamePad, so the TV mirrors what is being
    * entered. The password is masked for the same reason it is on the pad —
    * display text is already the masked form. */
   if (cobalt_render_reader(r)) {
      char shown[128];
      char caption[96];
      cobalt_keyboard_display_text(&s->kb, shown, sizeof(shown));
      snprintf(caption, sizeof(caption), "%s, on the GamePad", label);
      const SDL_Rect panel = cobalt_typing_area(r);
      cobalt_draw_typing_panel(r, &panel, caption, shown);
      return;
   }

   const int top = cobalt_content_top(r);
   const int value_h = m->font_body * 2;

   SDL_Rect value_rect = { m->pad_edge, top, m->width - 2 * m->pad_edge, value_h };
   cobalt_draw_tile(r, &value_rect, 1.0f);

   char shown[128];
   cobalt_keyboard_display_text(&s->kb, shown, sizeof(shown));
   const int text_h = cobalt_font_line_height(r, COBALT_FONT_BODY);
   cobalt_draw_text_fitted(r, COBALT_FONT_BODY, shown, value_rect.x + m->pad_tile,
                           value_rect.y + (value_h - text_h) / 2,
                           value_rect.w - 2 * m->pad_tile, COBALT_COLOUR_TEXT);

   SDL_Rect keys = {
      m->pad_edge,
      value_rect.y + value_h + m->gap,
      m->width - 2 * m->pad_edge,
      cobalt_keyboard_height(surface),
   };
   cobalt_keyboard_draw(&s->kb, r, surface, &keys);
}

static void
encode_url(cobalt_signin *s, const char *url)
{
   if (strcmp(s->qr_url, url) == 0) {
      return;
   }
   snprintf(s->qr_url, sizeof(s->qr_url), "%s", url);
   s->qr_size = 0;
   uint8_t *modules = NULL;
   int size = 0;
   /* A longer URL only fits at the lower correction level. */
   if (wf_qr_encode(url, WF_QR_ECC_M, &modules, &size) != WF_OK) {
      modules = NULL;
      if (wf_qr_encode(url, WF_QR_ECC_L, &modules, &size) != WF_OK) {
         modules = NULL;
      }
   }
   if (modules && size <= WF_QR_MAX_SIZE) {
      memcpy(s->qr, modules, (size_t) size * (size_t) size);
      s->qr_size = size;
   }
   free(modules);
}

/*
 * An OAuth sign-in waiting for approval, drawn the same on both screens so it
 * works with the TV off: the QR code on the left, what to type on the right.
 */
static void
draw_waiting(cobalt_signin *s, cobalt_render *r, cobalt_surface_id surface)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);
   const bool direct = cobalt_session_code_entry();
   const char *url = cobalt_session_pair_url();

   if (url[0]) {
      encode_url(s, url);
   }
   /* A URL past the encoder's limit has no code to scan, only the link. */
   const bool no_qr = url[0] && s->qr_size == 0;
   cobalt_draw_page_title(r, no_qr ? "Open the link to sign in" : "Scan to sign in",
                          no_qr ? "The link is too long for a QR code"
                                : "Approve on your phone or computer");

   const int top = cobalt_content_top(r);
   const int button_h = m->font_body * 2;
   const int buttons_y = m->height - m->pad_edge - button_h;
   const int room = buttons_y - m->gap - top;

   int text_x = m->pad_edge;
   if (url[0]) {
      const int px = cobalt_qr_module_px(s->qr_size, room, 10);
      if (px > 0) {
         cobalt_qr_draw(r, s->qr, s->qr_size, px, m->pad_edge, top);
         text_x += (s->qr_size + 8) * px + m->pad_edge;
      }
   }
   const int text_w = m->width - m->pad_edge - text_x;
   const int line = cobalt_font_line_height(r, COBALT_FONT_CAPTION);
   int y = top;

   if (!url[0]) {
      cobalt_draw_text(r, COBALT_FONT_BODY, "Contacting the server...", text_x, y,
                       COBALT_COLOUR_TEXT_DIM);
   } else {
      const char *fallback = cobalt_session_pair_short_url();
      const char *code = cobalt_session_pair_code();
      /* A link too long for a QR code fills the screen, so there a note takes
       * this line instead of going under the others. */
      const char *note = cobalt_session_code_note();
      const bool note_above = no_qr && note[0];
      cobalt_draw_text_fitted(r, COBALT_FONT_CAPTION,
                              note_above ? note : no_qr ? "Open:" : "Or open:",
                              text_x, y, text_w,
                              note_above ? COBALT_COLOUR_ERROR : COBALT_COLOUR_TEXT_DIM);
      y += line;
      /* The full authorisation URL is long; it is only spelled out when the
       * server gave nothing shorter. */
      const char *spelled = fallback[0] ? fallback : url;
      y += cobalt_draw_text_wrapped(r, COBALT_FONT_CAPTION, spelled, text_x, y,
                                    text_w, no_qr ? 8 : 5,
                                    COBALT_COLOUR_TEXT) + m->gap;
      if (code[0]) {
         char shown[COBALT_OAUTH_CODE_MAX + 16];
         snprintf(shown, sizeof(shown), direct ? "Match code: %s" : "Code: %s", code);
         cobalt_draw_text_fitted(r, COBALT_FONT_HEADING, shown, text_x, y, text_w,
                                 COBALT_COLOUR_TEXT);
         y += cobalt_font_line_height(r, COBALT_FONT_HEADING) + m->gap;
         if (direct) {
            y += cobalt_draw_text_wrapped(r, COBALT_FONT_CAPTION,
                                          "After approving, check your phone shows this code.",
                                          text_x, y, text_w, 2, COBALT_COLOUR_TEXT) + m->gap;
         }
      }
      /* A note takes this line: the GamePad has no room for both. */
      if (note[0] && !note_above) {
         cobalt_draw_text_wrapped(r, COBALT_FONT_CAPTION, note, text_x, y, text_w, 2,
                                  COBALT_COLOUR_ERROR);
      } else {
         cobalt_draw_text(r, COBALT_FONT_CAPTION, "Waiting for approval...", text_x, y,
                          COBALT_COLOUR_TEXT_DIM);
      }
   }

   const int button_w = (m->width - 2 * m->pad_edge - text_x + m->pad_edge - m->gap) / 2;
   const int text_off = (button_h - cobalt_font_line_height(r, COBALT_FONT_BODY)) / 2;
   const SDL_Rect cancel = { text_x, buttons_y, button_w, button_h };
   cobalt_draw_tile(r, &cancel, 0.0f);
   cobalt_draw_text_centred(r, COBALT_FONT_BODY, "B: Cancel", cancel.x,
                            cancel.y + text_off, cancel.w, COBALT_COLOUR_TEXT);
   SDL_Rect type = { 0, 0, 0, 0 };
   if (direct && url[0]) {
      type = (SDL_Rect) { cancel.x + button_w + m->gap, buttons_y, button_w, button_h };
      cobalt_draw_tile(r, &type, 0.0f);
      cobalt_draw_text_centred(r, COBALT_FONT_BODY, "X: Type code", type.x,
                               type.y + text_off, type.w, COBALT_COLOUR_TEXT);
   }
   if (surface == COBALT_SURFACE_DRC) {
      s->cancel_hit = cancel;
      s->code_hit = type;
      s->wait_hit_valid = true;
   }
}

static void
draw_fields(cobalt_signin *s, cobalt_render *r, cobalt_surface_id surface)
{
   const cobalt_metrics *m = cobalt_render_metrics(r);
   const bool touchable = (surface == COBALT_SURFACE_DRC);

   const bool direct = cobalt_session_oauth_direct_available();
   cobalt_draw_page_title(r, "Sign in",
                          direct ? "Sign in with your handle, or a legacy app password"
                                 : "Leave App password empty to use browser OAuth");

   const int top = cobalt_content_top(r);
   const int row_w = m->width - 2 * m->pad_edge;
   const int row_gap = m->gap;

   /*
    * A field row stacks its label above its value, so the height comes from
    * the two fonts rather than a guess. The floor keeps the row a usable touch
    * target if the font failed to load and the line heights come back as zero.
    */
   const int label_h = cobalt_font_line_height(r, COBALT_FONT_CAPTION);
   const int value_h = cobalt_font_line_height(r, COBALT_FONT_BODY);
   int row_h = m->pad_tile + label_h + value_h;
   if (row_h < m->font_body * 2) {
      row_h = m->font_body * 2;
   }
   /* Four rows, the buttons and two lines of status have to fit: on the
    * GamePad the natural height pushes the buttons and every message off the
    * bottom. The two text lines are the floor. */
   const int status_h = 2 * cobalt_font_line_height(r, COBALT_FONT_CAPTION);
   const int fit = (m->height - top - status_h - m->pad_edge / 2 - 5 * row_gap) / 5;
   if (row_h > fit) {
      row_h = fit > label_h + value_h ? fit : label_h + value_h;
   }
   const int inset = (row_h - label_h - value_h) / 2 < m->pad_tile / 2
                        ? (row_h - label_h - value_h) / 2 : m->pad_tile / 2;

   int y = top;
   for (int i = 0; i <= ROW_SHOW_PASSWORD; i++) {
      SDL_Rect row = { m->pad_edge, y, row_w, row_h };
      const bool focused = (s->focus == i);
      cobalt_draw_tile(r, &row, focused ? 1.0f : 0.0f);

      if (i == ROW_SHOW_PASSWORD) {
         /* A toggle, not a field: its value is On or Off, never the password. */
         cobalt_draw_text(r, COBALT_FONT_CAPTION, "Show app password",
                          row.x + m->pad_tile, row.y + inset,
                          COBALT_COLOUR_TEXT_DIM);
         cobalt_draw_text(r, COBALT_FONT_BODY, s->show_password ? "On" : "Off",
                          row.x + m->pad_tile,
                          row.y + inset + label_h,
                          COBALT_COLOUR_TEXT);
      } else {
         cobalt_draw_text(r, COBALT_FONT_CAPTION, FIELDS[i].label,
                          row.x + m->pad_tile, row.y + inset,
                          COBALT_COLOUR_TEXT_DIM);

         char scratch[COBALT_PASSWORD_MAX];
         const char *shown = field_display(s, i, scratch, sizeof(scratch));

         size_t capacity = 0;
         const char *raw = field_buffer(s, i, &capacity);
         const bool empty = (!raw || raw[0] == '\0');

         cobalt_draw_text_fitted(r, COBALT_FONT_BODY, shown,
                                 row.x + m->pad_tile,
                                 row.y + inset + label_h,
                                 row_w - 2 * m->pad_tile,
                                 empty ? COBALT_COLOUR_TEXT_DIM : COBALT_COLOUR_TEXT);
      }

      if (touchable) {
         s->hit[i] = row;
      }
      y += row_h + row_gap;
   }

   const int submit_w = direct ? (row_w - m->gap) / 2 : row_w;
   SDL_Rect submit = { m->pad_edge, y, submit_w, row_h };
   cobalt_draw_tile(r, &submit, s->focus == ROW_SUBMIT ? 1.0f : 0.0f);
   const int submit_h = cobalt_font_line_height(r, COBALT_FONT_HEADING);
   cobalt_draw_text_centred(r, COBALT_FONT_HEADING, "Sign in", submit.x,
                            submit.y + (row_h - submit_h) / 2, submit.w,
                            COBALT_COLOUR_ACCENT_TEXT);
   SDL_Rect oauth = { submit.x + submit_w + m->gap, y, submit_w, row_h };
   if (direct) {
      cobalt_draw_tile(r, &oauth, s->focus == ROW_OAUTH ? 1.0f : 0.0f);
      cobalt_draw_text_centred(r, COBALT_FONT_HEADING, "Sign in with QR", oauth.x,
                               oauth.y + (row_h - submit_h) / 2, oauth.w,
                               COBALT_COLOUR_ACCENT_TEXT);
   }
   if (touchable) {
      s->hit[ROW_SUBMIT] = submit;
      s->hit[ROW_OAUTH] = oauth;
      s->hit_valid = true;
   }

   y += row_h + row_gap;
   /* If sign-in cannot work at all, say so here rather than letting someone
    * type a password into a build that was never going to send it. */
   const char *blocker = cobalt_session_blocker();
   if (blocker && !cobalt_session_busy()) {
      char note[COBALT_MESSAGE_MAX];
      snprintf(note, sizeof(note), "Sign-in is unavailable: %s. "
                                   "See Diagnostics.", blocker);
      cobalt_draw_text_wrapped(r, COBALT_FONT_CAPTION, note, m->pad_edge, y,
                               row_w, 2, COBALT_COLOUR_ERROR);
   } else {
      /* In the same place: nothing else matters while sign-in cannot work. */
      draw_status(s, r, y);
   }
}

void
cobalt_signin_draw(cobalt_signin *s, cobalt_render *r, cobalt_surface_id surface)
{
   if (!s || !r) {
      return;
   }

   if (s->typing_code && cobalt_session_code_entry()) {
      draw_editing(s, r, surface);
   } else if (cobalt_session_busy() && cobalt_session_signing_in_with_oauth()) {
      draw_waiting(s, r, surface);
   } else if (s->editing >= 0) {
      draw_editing(s, r, surface);
   } else {
      draw_fields(s, r, surface);
   }
}
