#include "disc.h"

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../core/canvas.h"
#include "../core/iso9660.h"
#include "../platform/platform.h"
#include "menu.h"
#include "player.h"
#include "resume.h"
#include "settings.h"
#include "sfx.h"

#define DISC_SPRITES 512
#define LAYER_W     960
#define LAYER_H     544
#define UNITS_W     854.0f
#define UNITS_H     480.0f
#define QUIT_HOLD   1500000          /* us Circle is held to leave the disc */
#define SEEK_US     1200000          /* a jump in the title that plays: first onChapter waits (Spriggan's preview) */
#define SEEK_REOPEN_US 1000000       /* another title: a page that covers the picture waits on it, so no longer */
#define HOLD_US     1500000          /* a title after a menu video: its first picture waits this long for the menu layer to go */
#define COVER_US    0                /* a menu video under a cover: first onChapter waits this long */
#define SEEK_NEAR   (10 * 90000)     /* a jump this short (90 kHz) is no seek */
#define STATE_MAX   4096

struct disc {
    char path[512];
    umd_source src;
    iso_volume vol;
    menu *m;
    player *pl;
    int title;                /* 1-based, of pl */
    int last_chapter;
    int first_chapter;        /* the chapter playback started in, 0 until it started */
    int catching_up;          /* reporting the chapters passed during the first event's delay */
    int reporting;            /* the chapter whose onChapter runs: what getPlayerStatus says */
    /* Where a frame's time goes, logged every 5 s: the menus' scripts and animations, their
       drawing, the check for a drawn layer, and the player (decoding and presenting). */
    struct {
        uint64_t since, script, draw, scan, player;
        int frames, draws;
    } perf;
    uint64_t play_at;         /* when the menus last asked to play a title */
    int pic_logged;           /* the first picture of the title played last was logged */
    int hold;                 /* the title's first picture waits for the menus to clear the screen (HOLD_US) */
    int covered;              /* a page with no buttons covered the screen then, for a menu video */
    uint64_t seek_until;      /* the first chapter event of a title waits until then */
    int one_chapter;          /* the play being started ends at its next chapter */
    int left_title;           /* the title stop() closed, and where it was: a replay from there */
    uint64_t left_pos;        /* close by needs no seek */
    int end_sent;             /* menu_playlist_ended was called for pl */
    /* what stop() left, for resume() */
    int stopped_title, stopped_audio, stopped_sub;
    uint64_t stopped_pos;
    int audio, subtitle;      /* streams the menus asked for */
    int menu_video;           /* the title playing is a menu's own video: no resume point */
    int window_on;
    float window[4];          /* screen fractions */
    canvas layer;
    /* Where the GPU draws the menus (the Vita): their pictures instead of the layer's pixels. */
    plat_sprite sprites[DISC_SPRITES];
    int sprite_count;
    uint32_t layer_id;
    int layer_shown;          /* the menus have something on screen */
    int menu_wide;            /* the menus drew at the sides, outside a 4:3 picture: player_set_menu_wide */
    float menu_scale;         /* player_menu_scale of the last player */
    uint32_t presented;       /* layer_id last presented without a player */
    uint64_t circle_since;
    int menus_ended;          /* controller.end: the disc finished, nothing to continue */
    int resumed;              /* the movie was resumed directly: the menus have not started */
    int skip_intros;          /* on the way to the menu: clips other than the movie end at once */
    int pending_end;          /* a skipped clip, whose end the menus hear next frame */
};

/* The key of the disc's saved state: its file name, as for resume.txt. */
static const char *state_key(const disc *d)
{
    const char *s = strrchr(d->path, '/'), *c = strrchr(d->path, ':'), *b = strrchr(d->path, '\\');
    if (c && (!s || c > s))
        s = c;
    if (b && (!s || b > s))
        s = b;
    return s ? s + 1 : d->path;
}

/* ---- the player the menus drive ---- */

static uint8_t *d_read(void *user, const char *path, uint32_t *size)
{
    disc *d = user;
    iso_entry e;
    uint8_t *buf;

    if (iso_find(&d->vol, path, &e) < 0 || e.is_dir || !(buf = malloc(e.size ? e.size : 1)))
        return NULL;
    if (iso_read(&d->vol, &e, 0, buf, e.size) != (int64_t)e.size) {
        free(buf);
        return NULL;
    }
    *size = e.size;
    return buf;
}

/* The menus number subtitle tracks from 0 (0xBD80 is track 0); the player takes the substream,
   0x80 and up. Audio needs no change: audio substreams start at 0. */
static int to_substream(int subtitle) { return subtitle >= 0 ? 0x80 + subtitle : -1; }
static int from_substream(int sub) { return sub >= 0x80 ? sub - 0x80 : -1; }

static void start(disc *d, int title, int chapter, uint64_t pos)
{
    player_options opt = {.iso_path = d->path, .title = title - 1, .audio = d->audio, .menu = 1, .chapter = chapter,
                          .start_pts = pos, .subtitle = to_substream(d->subtitle), .one_chapter = d->one_chapter,
                          .interactive = menu_interactive(d->m)};

    player_close(d->pl);
    d->pl = player_open(&opt);
    d->title = title;
    d->last_chapter = 0;
    d->first_chapter = 0;
    d->catching_up = 0;
    d->end_sent = 0;
    d->seek_until = plat_time_us() + SEEK_REOPEN_US;
    /* A title stopped and played again from its start, when it was short or near its start:
       La Blue Girl Returns stops and replays its 1 s menu video, covering the menu until
       onChapter, so a 1 s wait left it covered and took no input. */
    if (d->pl && title == d->left_title && chapter <= 1 && pos == 0) {
        uint64_t at = player_title_start(d->pl);
        if ((d->left_pos > at ? d->left_pos - at : at - d->left_pos) <= SEEK_NEAR)
            d->seek_until = 0;
    }
    d->left_title = 0;
    if (!d->pl) {
        plat_log("disc: cannot play title %d\n", title);
        return;
    }
    if (d->window_on)
        player_set_window(d->pl, d->window);
    d->layer_id++;            /* hand the menu layer to the new player */
}

/* Remembers where the playing title is, for resume(): only for a main video (a movie or an
   episode, see menu_title_resumable) that is neither a menu's own video nor played to its end.
   2 Fast 2 Furious plays a one-second blank between the movie and its menu, and a resume into
   it replayed the blank. */
static void keep_place(disc *d)
{
    if (!d->pl || d->menu_video || player_title_ended(d->pl) || !menu_title_resumable(d->m, d->title))
        return;
    d->stopped_title = d->title;
    d->stopped_pos = player_position(d->pl);
    d->stopped_audio = player_audio(d->pl);
    d->stopped_sub = from_substream(player_subtitle(d->pl));
}

static void d_play(void *user, int playlist, int chapter, int audio, int subtitle, int menu_mode, int one_chapter)
{
    disc *d = user;

    d->play_at = plat_time_us();
    d->pic_logged = 0;
    d->covered = menu_mode && !menu_has_focus(d->m) && menu_active_page(d->m) >= 0;
    /* Another title replacing the movie (Circle opens the menu over it): keep the movie's
       place for resume(), as a stop would. */
    if (d->title != playlist)
        keep_place(d);
    /* On the way to the menu after a resumed movie: a logo or a warning ends as it starts;
       a menu video, the movie or a menu page ends the skipping. */
    if (d->skip_intros) {
        if (menu_mode || menu_title_resumable(d->m, playlist) || menu_has_focus(d->m)) {
            d->skip_intros = 0;
        } else {
            player_close(d->pl);
            d->pl = NULL;
            d->title = playlist;
            d->menu_video = 0;
            d->pending_end = playlist;
            return;
        }
    }
    /* A movie or a clip that follows a menu video while the menus still show (Detonator's icons
       slide out as the first clip starts; The Community Project fades a black curtain in over the
       menu video and out again): its first picture would show under what is left of the pages,
       and in Fit while they last. It waits until they are gone, as on the PSP, where the title
       takes that long to start. */
    int hold = !menu_mode && d->menu_video && d->layer_shown;

    d->hold = 0;
    d->menu_video = menu_mode;
    /* The same title again (a looping menu video): restart it in place, which is quick, with
       its new audio and subtitles. Reopening it took a few frames on the Vita: The Transporter
       loops its menu video with the second audio track. */
    if (d->pl && d->title == playlist) {
        if (audio != d->audio) {
            d->audio = audio;
            player_set_audio(d->pl, audio);
        }
        if (subtitle != d->subtitle) {
            d->subtitle = subtitle;
            player_set_subtitle(d->pl, to_substream(subtitle));
        }
        /* A jump far into the title is a seek; a short one (Monty Python loops a 0.3 s chapter
           of its menu video) is not, and its chapters come at once. */
        uint64_t jump = player_restart(d->pl, chapter, one_chapter), now = plat_time_us();
        d->last_chapter = 0;
        d->first_chapter = 0;
        d->catching_up = 0;
        d->end_sent = 0;
        /* A short jump adds no wait, but the drive's seek to the title, if still under way, goes
           on: Kill Bill Vol. 1 plays a scene's preview and again 0.25 s later, and fades the
           scene's number out in onChapter. Coming at once, it hid the number of the first
           scene before it showed. */
        if (jump > SEEK_NEAR)
            d->seek_until = now + SEEK_US;
        else if (d->seek_until <= now)
            d->seek_until = 0;
        return;
    }
    d->audio = audio;
    d->subtitle = subtitle;
    /* Another title of the clip playing: a seek in the open player. Starship Troopers plays
       each scene's preview as a title of the movie's clip, and reopening the player for each
       stalled its scene list as it scrolled. */
    if (d->pl) {
        uint64_t jump = player_switch_title(d->pl, playlist - 1, chapter, audio, to_substream(subtitle), one_chapter);
        if (jump == UINT64_MAX)
            goto reopen;
        /* A short jump is no seek, as for the same title: Brave Story changes menus with
           0.5 s stills of one clip and opens the new page on the still's first chapter, which
           waited out the still and left the last page up. */
        d->title = playlist;
        d->last_chapter = 0;
        d->first_chapter = 0;
        d->catching_up = 0;
        d->end_sent = 0;
        d->seek_until = jump > SEEK_NEAR ? plat_time_us() + SEEK_REOPEN_US : 0;
        d->left_title = 0;
        return;
    }
reopen:
    d->one_chapter = one_chapter;
    start(d, playlist, chapter, 0);
    d->hold = hold && d->pl;
    d->one_chapter = 0;
}

static void d_play_on(void *user)
{
    disc *d = user;
    if (d->pl)
        player_play_on(d->pl);
}

static void d_stop(void *user)
{
    disc *d = user;

    if (!d->pl)
        return;
    keep_place(d);
    d->left_title = d->title;
    d->left_pos = player_position(d->pl);
    player_close(d->pl);
    d->pl = NULL;
    d->title = 0;
    d->layer_id++;
}

static int d_resume(void *user)
{
    disc *d = user;

    if (!d->stopped_title)
        return -1;
    d->menu_video = 0;
    d->audio = d->stopped_audio;
    d->subtitle = d->stopped_sub;
    start(d, d->stopped_title, 0, d->stopped_pos);
    /* A place saved at the very end (by earlier versions) is nothing to continue: the script
       then plays from the beginning, as it does without a resume point. */
    if (d->pl && d->stopped_pos + 90000 >= player_title_end(d->pl)) {
        player_close(d->pl);
        d->pl = NULL;
        d->title = 0;
        d->stopped_title = 0;
        return -1;
    }
    return d->pl ? 0 : -1;
}

static void d_status(void *user, menu_status *st)
{
    disc *d = user;

    memset(st, 0, sizeof(*st));
    st->subtitle = -1;
    if (!d->pl) {
        /* A clip skipped on the way to the menu has no player, and its end is still reported:
           the scripts ask which title ended (The Community Project, The Detonator). */
        st->playlist = d->title;
        return;
    }
    st->playing = !player_title_ended(d->pl);
    st->paused = player_paused(d->pl);
    st->playlist = d->title;  /* still the title that ended, while onPlayListEnd runs */
    st->chapter = d->reporting ? d->reporting : player_chapter(d->pl);
    st->audio = player_audio(d->pl);
    st->subtitle = from_substream(player_subtitle(d->pl));
    snprintf(st->mark_name, sizeof(st->mark_name), "%s", player_chapter_mark(d->pl, &st->mark_data));
}

static void d_audio(void *user, int audio)
{
    disc *d = user;
    d->audio = audio;
    if (d->pl)
        player_set_audio(d->pl, audio);
}

static void d_subtitle(void *user, int subtitle)
{
    disc *d = user;
    d->subtitle = subtitle;
    if (d->pl)
        player_set_subtitle(d->pl, to_substream(subtitle));
}

static void d_window(void *user, float x, float y, float w, float h)
{
    disc *d = user;

    /* The menus give the centre and size in their units; full screen means no window. */
    d->window_on = w > 0 && h > 0 && !(w >= UNITS_W && h >= UNITS_H);
    d->window[0] = (UNITS_W / 2 + x - w / 2) / UNITS_W;
    d->window[1] = (UNITS_H / 2 - y - h / 2) / UNITS_H;
    d->window[2] = w / UNITS_W;
    d->window[3] = h / UNITS_H;
    if (d->pl)
        player_set_window(d->pl, d->window_on ? d->window : NULL);
}

static void d_log(void *user, const char *msg)
{
    (void)user;
    plat_log("%s\n", msg);
}

static void d_sound(void *user, const int16_t *stereo, int frames)
{
    (void)user;
    if (stereo)
        sfx_play(stereo, frames);
    else
        sfx_stop();
}

/* ---- public ---- */

/* "title pos audio subtitle" of the title the disc was left in, then the menus' state. */
static int load_state(disc *d)
{
    static char text[STATE_MAX];
    unsigned long long pos;
    int n = 0;

    if (disc_state_load(state_key(d), text, sizeof(text)) < 0 ||
        sscanf(text, "%d %llu %d %d %n", &d->stopped_title, &pos, &d->stopped_audio, &d->stopped_sub, &n) < 4 || !n)
        return 0;
    d->stopped_pos = pos;
    /* Only a disc left in its main video continues; earlier versions also saved discs left
       in a menu or a clip, and those start from the beginning. */
    if (!d->stopped_title || !menu_title_resumable(d->m, d->stopped_title)) {
        d->stopped_title = 0;
        disc_state_save(state_key(d), NULL);
        return 0;
    }
    /* The scripts' saved data says whether the movie can be resumed (16 Blocks keeps
       g_nResumePossible there), so it is restored either way. */
    menu_set_state(d->m, text + n);
    return 1;
}

static void save_state(disc *d)
{
    static char text[STATE_MAX];
    int n;

    /* A disc continues only from its main video. Left before reaching it (in a logo, a
       warning, a menu), the next time it starts from the beginning: continuing made the
       scripts resume() into a clip or return to a menu, and Akira started its movie without
       the menus. Left in a clip after the movie, it continues the movie. */
    keep_place(d);
    if (d->menus_ended || !d->stopped_title) {
        disc_state_save(state_key(d), NULL);
        return;
    }
    menu_exit(d->m);
    n = snprintf(text, sizeof(text), "%d %llu %d %d ", d->stopped_title, (unsigned long long)d->stopped_pos,
                 d->stopped_audio, d->stopped_sub);
    if (menu_get_state(d->m, text + n, (int)sizeof(text) - n) > 0)
        disc_state_save(state_key(d), text);
}

disc *disc_open(const char *iso_path)
{
    disc *d = calloc(1, sizeof(disc));
    menu_player mp;
    char lang[3];

    if (!d)
        return NULL;
    snprintf(d->path, sizeof(d->path), "%s", iso_path);
    if (plat_iso_open(iso_path, &d->src) < 0 || iso_open(&d->vol, &d->src) < 0) {
        free(d);
        return NULL;
    }
    d->audio = 0;
    d->subtitle = -1;
    d->layer.w = LAYER_W;
    d->layer.h = LAYER_H;
    d->layer.stride = LAYER_W * 4;
    d->layer.rgba = calloc(LAYER_W * LAYER_H, 4);
    mp.user = d;
    mp.read_file = d_read;
    mp.play = d_play;
    mp.stop = d_stop;
    mp.resume = d_resume;
    mp.status = d_status;
    mp.set_audio = d_audio;
    mp.set_subtitle = d_subtitle;
    mp.set_window = d_window;
    mp.log = d_log;
    mp.sound = d_sound;
    mp.play_on = d_play_on;
    plat_language(lang);
    if (!d->layer.rgba || (d->m = menu_open(&mp, lang)) == NULL) {
        disc_close(d);
        return NULL;
    }
    plat_log("disc: running the menus of %s\n", iso_path);
    /* An interactive disc continues its story through its script. Any other disc left in its
       movie resumes the movie itself, with the scripts' data restored for the menu button
       and the movie's end: continuing through the script sent 12 Monkeys to its menu and
       others into clips. A disc left anywhere else starts from the beginning. */
    if (load_state(d)) {
        if (menu_interactive(d->m) && menu_continue(d->m)) {
            plat_log("disc: continuing where it was left\n");
            return d;
        }
        if (!menu_interactive(d->m) && d_resume(d) == 0) {
            d->resumed = 1;
            plat_log("disc: resuming the movie\n");
            return d;
        }
    }
    menu_start(d->m);
    return d;
}

static int layer_has_pixels(const canvas *c)
{
    for (int i = 3; i < c->w * c->h * 4; i += 4 * 61)   /* a sparse look is enough */
        if (c->rgba[i])
            return 1;
    return 0;
}

/* 1 when the menus draw something at the sides of a 4:3 picture, but not across the whole screen,
   as a cover or a background does. */
static int layer_uses_sides(const canvas *c)
{
    int edge = c->w / 8 - c->w / 60;
    for (int y = 0; y < c->h; y += 4) {
        const uint8_t *row = c->rgba + (size_t)y * (size_t)c->stride;
        for (int x = 0; x < edge; x += 4)
            if ((row[x * 4 + 3] > 8 || row[(c->w - 1 - x) * 4 + 3] > 8) && !(row[3] > 8 && row[(c->w - 1) * 4 + 3] > 8))
                return 1;
    }
    return 0;
}

/* A title other than a menu's own video is playing, and has not ended. */
static int movie_playing(const disc *d)
{
    return d->pl && !d->menu_video && !player_title_ended(d->pl);
}

/* The menus have the buttons: a page with buttons is active, and over the movie it shows
   something. Valiant leaves its p_PLCO_1, buttons with nothing drawn, active while the scene
   it started plays; Triangle then has to open the options panel, not the disc's menu. */
static int menus_take_input(const disc *d)
{
    return menu_has_focus(d->m) && (!movie_playing(d) || d->layer_shown);
}

/* Circle during the movie: the disc's main menu. The PSP's menu button is pressed for it, and
   pressed again while the movie still plays under a page the press opened: Saw answers the
   first press with its scene list over the movie, whose own Back only hides it, and stops the
   movie for the main menu at the second. Three presses at most, for discs that ignore it. */
static void to_main_menu(disc *d)
{
    /* After a direct resume the disc's start-up never ran: its menu button may restart the
       disc, or its continue resume the movie, depending on the state it saved. Start the
       menus from the beginning instead, ending each logo and warning as it starts, so the
       menu comes up at once. The movie's place is kept for Play. */
    if (d->resumed) {
        d->resumed = 0;
        d_stop(d);
        d->skip_intros = 1;
        plat_log("disc: to the menu, skipping the intros\n");
        menu_start(d->m);
        return;
    }
    /* A clip that locks the menus' input (a warning, a logo) ends as the +10 s skip would end
       it, and the script goes on from its own end of the clip: House on Haunted Hill locks
       keys for its warning and unlocks them, and closes the page that holds the lock, when
       the warning ends; its menu button starts the menu with the lock still on, and nothing
       on the menu took a key. */
    if (d->pl && !player_title_ended(d->pl) && menu_input_locked(d->m) && !menu_title_resumable(d->m, d->title)) {
        plat_log("disc: the menu button during a locked clip, ending the clip\n");
        player_close(d->pl);
        d->pl = NULL;
        d->menu_video = 0;
        d->pending_end = d->title;
        return;
    }
    /* Again while the movie still plays under a page the press opened: Saw and Valiant show
       their chapter list over the movie first. Whether the page shows something is only known
       once it is drawn, so a newly active page with buttons counts. */
    for (int i = 0; i < 3; i++) {
        int page = menu_active_page(d->m);
        menu_menu_button(d->m);
        if (!movie_playing(d) || !menu_has_focus(d->m) || menu_active_page(d->m) == page)
            break;
    }
}

int disc_update(disc *d, uint32_t pressed)
{
    uint32_t held = plat_buttons();
    int menu_focus = menus_take_input(d);
    plat_present_info info;

    /* Select, or holding Circle, leaves the disc. */
    if (pressed & PLAT_BTN_SELECT)
        return 0;
    if (held & PLAT_BTN_CIRCLE) {
        if (!d->circle_since)
            d->circle_since = plat_time_us();
        else if (plat_time_us() - d->circle_since > QUIT_HOLD)
            return 0;
    } else {
        d->circle_since = 0;
    }

    if (d->pending_end) {      /* a clip skipped on the way to the menu */
        int t = d->pending_end;
        d->pending_end = 0;
        menu_playlist_ended(d->m, t);
    }
    if (d->pl && !d->pic_logged && player_has_picture(d->pl)) {
        d->pic_logged = 1;
        plat_log("disc: first picture %.0f ms after the play%s\n", (plat_time_us() - d->play_at) / 1000.0,
                 d->covered ? " (under a cover)" : "");
    }
    /* Playback events, before the menus run this frame. */
    if (d->pl) {
        int ch = player_chapter(d->pl), ended = player_title_ended(d->pl), first = d->last_chapter == 0;
        /* Once a picture is out, after the drive's seek to a new title or a far chapter, and
           not while an animation locks the menus (or just before the title ends): Austin
           Powers covers its scene preview as it starts one and uncovers it in onChapter; The
           Goonies ignores onChapter until its scene page has finished opening, under a lock,
           and until a new scene's 0.5 s animation has ended. */
        /* A menu video started under a page without buttons, a cover the script closes in its first
           onChapter (Kill Bill's black page after its scene list), shows when its picture is out:
           the wait for a drive's seek would only keep the screen black. */
        uint64_t seek_until = d->seek_until;
        if (d->covered && seek_until > d->play_at + COVER_US)
            seek_until = d->play_at + COVER_US;
        int due = ended || (!menu_locked(d->m) && (!first || plat_time_us() >= seek_until));
        if (!d->first_chapter && player_started(d->pl))
            d->first_chapter = ch;
        if (ch != d->last_chapter && !due)
            d->catching_up = 1;
        /* A held first event is the chapter playback started in, and the ones passed since
           follow one a frame: Night Warriors opens its menu at chapter 1 of a video whose
           chapter 2 starts at 1 s. */
        /* So do the chapters a skip forward passed: The Island enables its main menu at
           chapter 2 of its menu video, and a skip into chapter 3 left the menu without input. */
        if (first && d->first_chapter)
            ch = d->first_chapter;
        else if ((d->catching_up || d->last_chapter) && ch > d->last_chapter + 1)
            ch = d->last_chapter + 1;
        if (ch != d->last_chapter && player_started(d->pl) && due) {
            if (first)
                plat_log("disc: first chapter event %.0f ms after the play\n", (plat_time_us() - d->play_at) / 1000.0);
            d->catching_up |= first;
            d->last_chapter = ch;
            d->reporting = ch;
            menu_chapter_changed(d->m, ch);
            d->reporting = 0;
        } else if (ch == d->last_chapter) {
            d->catching_up = 0;
        }
    }
    if (d->pl && !player_title_ended(d->pl)) {
        uint32_t data;
        const char *mark = player_next_event(d->pl, &data);
        if (mark) {
            char name[25];
            snprintf(name, sizeof(name), "%s", mark);   /* the handler may stop the player */
            menu_mark_reached(d->m, name, data);
        }
    }
    /* The end once every chapter passed has been reported: The Clone Wars opens its menu at
       chapter 2 of a one-second black title. */
    if (d->pl && player_title_ended(d->pl) && !d->end_sent && player_chapter(d->pl) == d->last_chapter) {
        d->end_sent = 1;
        /* A play of one chapter holds its last picture at the chapter's end, and the title
           has not ended: Temptation plays each of its still pages as a one-second chapter,
           and its onPlayListEnd for that title starts the disc over. */
        if (!player_title_held(d->pl))
            menu_playlist_ended(d->m, d->title);
    }
    if (d->pl && player_menu_requested(d->pl))
        to_main_menu(d);
    /* The Skip clips setting, for testing: ✕ or START ends a clip (a logo, a warning, an intro,
       a transition) when no menu takes the key, even while the disc locks its keys, and the
       script goes on from the clip's end. The movie, and the menus, keep their keys. */
    if (settings_get()->skip_clips && d->pl && !menu_focus && (pressed & (PLAT_BTN_CROSS | PLAT_BTN_START)) &&
        !player_title_ended(d->pl) && !menu_title_resumable(d->m, d->title)) {
        plat_log("disc: skipping title %d\n", d->title);
        player_close(d->pl);
        d->pl = NULL;
        d->menu_video = 0;
        d->pending_end = d->title;
        pressed &= ~(uint32_t)(PLAT_BTN_CROSS | PLAT_BTN_START);
    }
    /* On a page over the movie, Circle and Triangle go to the main menu too, as Circle does
       during the movie. On other pages Triangle does nothing: Spider-Man 2's warning cards
       would take it as "back to the main menu" and skip the movie. During the movie Triangle
       stays the options panel. */
    if (menu_focus && (pressed & (PLAT_BTN_CIRCLE | PLAT_BTN_TRIANGLE))) {
        int over_movie = movie_playing(d);
        if (over_movie)
            to_main_menu(d);
        pressed &= over_movie ? ~(uint32_t)(PLAT_BTN_CIRCLE | PLAT_BTN_TRIANGLE) : ~(uint32_t)PLAT_BTN_TRIANGLE;
    }

    uint64_t t0 = plat_time_us(), t1, t2, t3, t4;
    if (!d->perf.since)
        d->perf.since = t0;
    if (!menu_update(d->m, menu_focus ? pressed : 0, menu_focus ? held : 0, t0)) {
        d->menus_ended = 1;
        return 0;
    }
    t1 = t2 = t3 = plat_time_us();
    /* The menu layer before the player draws, so a frame never shows with the last frame's
       layer (it decides between Fit and the user's screen mode). */
    if (menu_dirty(d->m) && plat_draws_sprites()) {
        d->sprite_count = menu_sprites(d->m, d->sprites, DISC_SPRITES, &d->layer_shown);
        t2 = t3 = plat_time_us();
        d->layer_id++;
        d->perf.draws++;
    } else if (menu_dirty(d->m)) {
        menu_draw(d->m, &d->layer);
        t2 = plat_time_us();
        d->layer_shown = layer_has_pixels(&d->layer);
        d->menu_wide |= d->layer_shown && layer_uses_sides(&d->layer);
        t3 = plat_time_us();
        d->layer_id++;
        d->perf.draws++;
    }
    /* The menus clear only when the picture is out: The Community Project closes its pages as
       a chapter is picked and opens a black curtain 40 ms later, until onChapter. Released in
       that gap, the movie's first pictures showed under the curtain in Fit, then in Zoom. */
    if (d->hold && ((!d->layer_shown && d->pl && player_picture_ready(d->pl)) || plat_time_us() - d->play_at >= HOLD_US))
        d->hold = 0;
    if (d->pl) {
        player_set_hold(d->pl, d->hold);
        player_set_menu_wide(d->pl, d->menu_wide);
        player_set_layer(d->pl, d->layer_shown ? d->layer.rgba : NULL, d->layer.w, d->layer.h, d->layer.stride,
                         d->layer_id);
        player_set_sprites(d->pl, plat_draws_sprites() ? d->sprites : NULL, d->sprite_count);
    }
    if (menu_focus || menus_take_input(d)) {
        int tx, ty, down = plat_touch(&tx, &ty);
        if (down && d->menu_scale > 1) {
            tx = 480 + (int)lrintf((float)(tx - 480) / d->menu_scale);
            ty = 272 + (int)lrintf((float)(ty - 272) / d->menu_scale);
        }
        menu_touch(d->m, down, tx, ty);
    } else {
        menu_touch(d->m, 0, 0, 0);    /* a finger lifted as the menus closed is no tap */
    }
    if (d->pl)
        player_set_touch(d->pl, !(menu_focus || menus_take_input(d)));
    /* A press the menus took this frame is theirs, even if it closed their page: the Cross
       that picks a scene would otherwise also pause the movie it starts. */
    t4 = plat_time_us();
    if (d->pl && !player_update(d->pl, menu_focus || menus_take_input(d) ? 0 : pressed)) {
        /* The player only stops by itself on an error. */
        player_close(d->pl);
        d->pl = NULL;
    }
    if (d->pl)
        d->menu_scale = player_menu_scale(d->pl);
    d->perf.script += t1 - t0;
    d->perf.draw += t2 - t1;
    d->perf.scan += t3 - t2;
    d->perf.player += plat_time_us() - t4;
    /* A frame over 40 ms (two refreshes and more): what it was spent on. */
    if (plat_time_us() - t0 > 40000)
        plat_log("perf: slow frame %.0f ms: %.0f ms scripts, %.0f ms drawing, %.0f ms player\n",
                 (plat_time_us() - t0) / 1000.0, (t1 - t0) / 1000.0, (t2 - t1) / 1000.0, (plat_time_us() - t4) / 1000.0);
    if (++d->perf.frames, plat_time_us() - d->perf.since >= 5000000) {
        double secs = (double)(plat_time_us() - d->perf.since) / 1e6, n = d->perf.frames;
        plat_log("perf: %.1f frames/s, %d menu draws; per frame %.1f ms scripts, %.1f ms drawing, %.1f ms layer check, "
                 "%.1f ms player\n", n / secs, d->perf.draws, d->perf.script / n / 1000, d->perf.draw / n / 1000,
                 d->perf.scan / n / 1000, d->perf.player / n / 1000);
        memset(&d->perf, 0, sizeof(d->perf));
    }
    if (d->pl && player_has_picture(d->pl)) {
        /* nothing more: the player presents the layer */
    } else if (d->pl && d->covered) {
        /* A menu video that starts under a cover page: the screen holds the last picture, the
           page that was showing, until the video's first picture is out, not a black cover. */
    } else if (d->presented != d->layer_id) {
        /* Nothing playing, or a title that has no picture yet (a page that covers the start of a
           menu video shows at once, not with its first frame): the menus alone, over black. */
        {
            d->presented = d->layer_id;
            memset(&info, 0, sizeof(info));
            info.ui_rgba = d->layer.rgba;
            info.ui_w = d->layer.w;
            info.ui_h = d->layer.h;
            info.ui_stride = d->layer.stride;
            info.ui_id = 0x20000000u | d->layer_id;
            info.ui_scale = d->menu_scale;
            if (plat_draws_sprites()) {
                info.ui_rgba = NULL;
                info.ui_sprites = d->sprites;
                info.ui_sprite_count = d->sprite_count;
            }
            plat_present(NULL, &info);
        }
    }
    return 1;
}

void disc_close(disc *d)
{
    if (!d)
        return;
    if (d->m)
        save_state(d);
    sfx_stop();
    player_close(d->pl);
    menu_close(d->m);
    free(d->layer.rgba);
    if (d->src.read_sectors)
        plat_iso_close(&d->src);
    free(d);
}
