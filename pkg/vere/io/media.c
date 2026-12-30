/// @file

#include "io/media.h"
#include "blob.h"
#include "blob/wire.h"
#include "io/bwire_http.h"
#include "noun.h"
#include "openssl/crypto.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define _MED_MAX_TOKENS   256u
#define _MED_MAX_RUNS     3u                  //  encoders at once
#define _MED_MAX_LIST     2000u               //  entries in one listing
#define _MED_MAX_PROBE    (256u * 1024u)
#define _MED_PIECE_MS     6000u
#define _MED_AHEAD        10u                 //  pieces to keep ready
#define _MED_BEHIND       10u                 //  pieces to keep once watched
#define _MED_REACH        3u                  //  wait for a run this far off
#define _MED_TICK_MS      100u
#define _MED_WAIT_MS      30000u
#define _MED_RETRY_MS     30000u              //  pause after two failed runs
#define _MED_IDLE_MS      60000u
#define _MED_MAX_TTL      (24u * 60u * 60u)

//  only real containers. a playlist or concat script can name other files,
//  and ffmpeg would open them.
//
#define _MED_FORMATS \
  "matroska,webm,mov,mp4,m4a,3gp,3g2,mj2,avi,mpegts,mpeg,asf,flv,ogg," \
  "mp3,flac,wav,aac,ac3,eac3"

typedef enum {
  _MED_FILE = 0,                              //  a blob as it is
  _MED_PULL = 1,                              //  a transfer still arriving
  _MED_HLS  = 2                               //  a blob, converted
} _med_kind_e;

struct _med_tok;

/* _med_run: one ffmpeg process.
*/
typedef struct _med_run {
  uv_process_t     pro_u;
  struct _u3_media* med_u;
  struct _med_tok* tok_u;                     //  null once the token is gone
  c3_c*            dir_c;                     //  to remove, if so
  c3_w             beg_w;                     //  first piece
  c3_w             nex_w;                     //  first piece not made yet
  c3_t             kil_t;                     //  told to die
  c3_t             sop_t;                     //  stopped, far enough ahead
} _med_run;

/* _med_tok: one link.
*/
typedef struct _med_tok {
  struct _med_tok* nex_u;
  c3_c             tok_c[33];
  c3_d             exp_d;                     //  uv_now() at which it expires
  c3_d             use_d;                     //  uv_now() at last request
  _med_kind_e      kin_e;
  c3_y             rot_y[32];
  c3_c             typ_c[64];
  c3_d             xfr_d;                     //  transfer id
  //
  c3_c*            src_c;                     //  hls: file to convert
  c3_c*            dir_c;                     //  hls: where pieces go
  c3_d             mil_d;                     //  hls: length in ms
  c3_w             hei_w;                     //  hls: height, or 0 to keep
  c3_w             aud_w;                     //  hls: which sound track
  c3_w             cur_w;                     //  hls: last piece asked for
  c3_w             ini_w;                     //  hls: run that made init
  c3_t             ini_t;                     //  hls: init is ready
  c3_w             end_w;                     //  hls: pieces in all, if known
  c3_w             bad_w;                     //  hls: runs that made nothing
  c3_d             bad_d;                     //  hls: uv_now() at the last one
  _med_run*        run_u;
} _med_tok;

/* _med_wait: a request for a piece that is not ready.
*/
typedef struct _med_wait {
  struct _med_wait*  nex_u;
  struct _med_wait** grd_u;                   //  request's pointer to us
  h2o_req_t*         rec_u;                   //  null once the client left
  c3_c               tok_c[33];
  c3_ws              pie_w;                   //  piece, or -1 for init
  c3_d               end_d;                   //  uv_now() at which to give up
} _med_wait;

/* _med_link: a file to hash.
*/
typedef struct _med_link {
  uv_work_t         wok_u;
  struct _med_link* nex_u;
  struct _u3_media* med_u;
  u3_blob*          lob_u;
  c3_c*             src_c;
  c3_o              ok_o;
  c3_y              rot_y[32];
  c3_d              len_d;
  u3_media_reply_f  fun_f;
  void*             ptr_v;
} _med_link;

/* _med_probe: an ffprobe process.
*/
typedef struct _med_probe {
  uv_process_t      pro_u;
  uv_pipe_t         pyp_u;
  uv_timer_t        tim_u;
  struct _u3_media* med_u;
  c3_w              opn_w;                    //  handles not closed yet
  c3_t              end_t;                    //  exited
  c3_t              eof_t;                    //  output complete
  c3_t              bad_t;
  c3_t              don_t;                    //  replied
  c3_c*             buf_c;
  size_t            len_i;
  u3_media_reply_f  fun_f;
  void*             ptr_v;
} _med_probe;

typedef struct _u3_media {
  u3_pier*    pir_u;
  c3_c*       tmp_c;                          //  <pier>/.urb/media
  volatile c3_t hal_t;                        //  stopping
  uv_timer_t  tim_u;
  c3_t        tik_t;                          //  timer is running
  c3_w        run_w;                          //  live processes
  _med_tok*   tok_u;
  _med_wait*  wat_u;
  _med_link*  lin_u;                          //  head is being hashed
} u3_media;

/* string building
*/

typedef struct { c3_c* str_c; size_t len_i; size_t cap_i; } _med_buf;

static void
_buf_mem(_med_buf* buf_u, const c3_c* str_c, size_t len_i)
{
  if ( buf_u->len_i + len_i + 1u > buf_u->cap_i ) {
    buf_u->cap_i = 2u * (buf_u->len_i + len_i + 256u);
    buf_u->str_c = c3_realloc(buf_u->str_c, buf_u->cap_i);
  }
  memcpy(buf_u->str_c + buf_u->len_i, str_c, len_i);
  buf_u->len_i += len_i;
  buf_u->str_c[buf_u->len_i] = 0;
}

static void
_buf_fmt(_med_buf* buf_u, const c3_c* fmt_c, ...)
{
  c3_c    tmp_c[512];
  va_list arg_u;
  va_start(arg_u, fmt_c);
  c3_i len_i = vsnprintf(tmp_c, sizeof(tmp_c), fmt_c, arg_u);
  va_end(arg_u);
  if ( len_i > 0 ) _buf_mem(buf_u, tmp_c, c3_min((size_t)len_i, sizeof(tmp_c) - 1u));
}

/* _buf_str(): append [str_c] as a JSON string.
*/
static void
_buf_str(_med_buf* buf_u, const c3_c* str_c)
{
  _buf_mem(buf_u, "\"", 1);
  for ( ; *str_c; str_c++ ) {
    if ( ('"' == *str_c) || ('\\' == *str_c) ) _buf_mem(buf_u, "\\", 1);
    _buf_mem(buf_u, str_c, 1);
  }
  _buf_mem(buf_u, "\"", 1);
}

/* _med_plain(): yes if [str_c] is UTF-8 with no control characters, so that
**   it survives JSON and comes back as the same path.
*/
static c3_t
_med_plain(const c3_c* str_c)
{
  const c3_y* s_y = (const c3_y*)str_c;
  while ( *s_y ) {
    c3_w n_w = (*s_y < 0x80u) ? 0 : ((*s_y & 0xe0u) == 0xc0u) ? 1
             : ((*s_y & 0xf0u) == 0xe0u) ? 2 : ((*s_y & 0xf8u) == 0xf0u) ? 3 : 9;
    if ( (9 == n_w) || (*s_y < 0x20u) || (0x7fu == *s_y) ) return 0;
    for ( s_y++; n_w; n_w--, s_y++ ) {
      if ( (*s_y & 0xc0u) != 0x80u ) return 0;
    }
  }
  return 1;
}

static void
_med_say(u3_media_reply_f fun_f, void* ptr_v, c3_i sas_i, const c3_c* err_c)
{
  c3_c bod_c[160];
  c3_i len_i = snprintf(bod_c, sizeof(bod_c), "{\"error\":\"%s\"}", err_c);
  fun_f(ptr_v, sas_i, bod_c, (size_t)len_i);
}

static void
_med_give(u3_media_reply_f fun_f, void* ptr_v, _med_buf* buf_u)
{
  fun_f(ptr_v, 200, buf_u->str_c, buf_u->len_i);
  c3_free(buf_u->str_c);
}

/* files
*/

/* _med_under(): yes if real path [pax_c] is in a folder the owner named.
*/
static c3_t
_med_under(const c3_c* pax_c)
{
  for ( c3_w i_w = 0; i_w < u3_Host.ops_u.med_w; i_w++ ) {
    c3_c*  dir_c = realpath(u3_Host.ops_u.med_c[i_w], NULL);
    size_t len_i = dir_c ? strlen(dir_c) : 0;
    c3_t   yes_t = dir_c && (0 == strncmp(pax_c, dir_c, len_i)) &&
                   ( (0 == pax_c[len_i]) || ('/' == pax_c[len_i]) ||
                     ('/' == dir_c[len_i - 1]) );
    free(dir_c);
    if ( yes_t ) return 1;
  }
  return 0;
}

/* _med_real(): resolve [pax_c], or null if it is outside the media folders.
*/
static c3_c*
_med_real(const c3_c* pax_c)
{
  if ( '/' != pax_c[0] ) return 0;
  c3_c* ral_c = realpath(pax_c, NULL);
  if ( ral_c && !_med_under(ral_c) ) {
    free(ral_c);
    return 0;
  }
  return ral_c;
}

/* _med_blob(): the file behind [rot_y]. a link must still lead into a media
**   folder. a file the store owns is named after its root.
*/
static c3_c*
_med_blob(u3_media* med_u, const c3_y rot_y[32])
{
  c3_c  hex_c[65];
  c3_c* pax_c = u3_blob_path(med_u->pir_u->lob_u, rot_y);
  if ( !pax_c ) return 0;
  u3_blob_hex(rot_y, hex_c);
  const c3_c* nam_c = strrchr(pax_c, '/');
  if ( (nam_c && (0 == strcmp(nam_c + 1, hex_c))) || _med_under(pax_c) ) {
    return pax_c;
  }
  free(pax_c);
  return 0;
}

/* _med_rmdir(): remove a folder of pieces, or a folder of such folders.
*/
static void
_med_rmdir(const c3_c* dir_c)
{
  DIR* dir_u = opendir(dir_c);
  if ( dir_u ) {
    struct dirent* ent_u;
    while ( (ent_u = readdir(dir_u)) ) {
      if ( '.' == ent_u->d_name[0] ) continue;
      c3_c        pax_c[2048];
      struct stat buf_u;
      snprintf(pax_c, sizeof(pax_c), "%s/%s", dir_c, ent_u->d_name);
      if ( 0 != lstat(pax_c, &buf_u) ) continue;
      if ( S_ISDIR(buf_u.st_mode) ) _med_rmdir(pax_c);
      else unlink(pax_c);
    }
    closedir(dir_u);
    rmdir(dir_c);
  }
}

/* conversion
*/

static void _med_tick_cb(uv_timer_t* tim_u);

static void
_med_tick_on(u3_media* med_u)
{
  if ( !med_u->tik_t && !med_u->hal_t ) {
    med_u->tik_t = 1;
    uv_timer_start(&med_u->tim_u, _med_tick_cb, _MED_TICK_MS, _MED_TICK_MS);
  }
}

/* u3_media_pieces(): how many pieces, and how long the last one is.
**
**   containers round their length up, so a tail under half a second may have
**   no picture in it. it is counted with the piece before.
*/
c3_w
u3_media_pieces(c3_d mil_d, c3_d* las_d)
{
  c3_d num_d = mil_d / _MED_PIECE_MS;
  c3_d rem_d = mil_d % _MED_PIECE_MS;
  if ( (rem_d >= 500u) || (0 == num_d) ) {
    *las_d = rem_d;
    return (c3_w)(num_d + 1u);
  }
  *las_d = _MED_PIECE_MS + rem_d;
  return (c3_w)num_d;
}

static c3_t
_med_has_piece(const _med_tok* tok_u, c3_w pie_w)
{
  c3_c pax_c[2048];
  snprintf(pax_c, sizeof(pax_c), "%s/%" PRIc3_w ".m4s", tok_u->dir_c, pie_w);
  return 0 == access(pax_c, R_OK);
}

/* _med_run_see(): note the pieces [run_u] has finished.
*/
static void
_med_run_see(_med_tok* tok_u, _med_run* run_u)
{
  while ( _med_has_piece(tok_u, run_u->nex_w) ) {
    //  ffmpeg writes its init before it finishes the first piece
    //
    if ( !tok_u->ini_t ) {
      tok_u->ini_t = 1;
      tok_u->ini_w = run_u->beg_w;
    }
    tok_u->bad_w = 0;
    run_u->nex_w++;
  }
}

static void
_med_run_kill(_med_run* run_u)
{
  if ( !run_u->kil_t ) {
    run_u->kil_t = 1;
    uv_process_kill(&run_u->pro_u, SIGKILL);
  }
}

static void
_med_run_close_cb(uv_handle_t* han_u)
{
  c3_free(han_u->data);
}

static void
_med_run_exit_cb(uv_process_t* pro_u, int64_t cod_i, c3_i sig_i)
{
  _med_run* run_u = pro_u->data;
  _med_tok* tok_u = run_u->tok_u;
  run_u->med_u->run_w--;

  if ( tok_u ) {
    _med_run_see(tok_u, run_u);
    tok_u->run_u = 0;
    if ( !run_u->kil_t ) {
      tok_u->bad_d = uv_now(u3L);
      if ( (0 == cod_i) && (0 == sig_i) ) {
        //  nothing to show past the end. a run that made nothing at all
        //  counts as a failure, or the wait for init would repeat it
        //
        tok_u->end_w = run_u->nex_w;
        if ( run_u->nex_w == run_u->beg_w ) tok_u->bad_w++;
      }
      else {
        u3l_log("media: ffmpeg failed (%d, signal %d)", (c3_i)cod_i, sig_i);
        tok_u->bad_w++;
      }
    }
  }
  if ( run_u->dir_c ) {
    _med_rmdir(run_u->dir_c);
    c3_free(run_u->dir_c);
  }
  uv_close((uv_handle_t*)pro_u, _med_run_close_cb);
}

/* _med_prune(): remove pieces outside [low_w, hig_w].
*/
static void
_med_prune(const _med_tok* tok_u, c3_w low_w, c3_w hig_w)
{
  DIR* dir_u = opendir(tok_u->dir_c);
  if ( !dir_u ) return;
  struct dirent* ent_u;
  while ( (ent_u = readdir(dir_u)) ) {
    c3_c* end_c;
    if ( (ent_u->d_name[0] < '0') || (ent_u->d_name[0] > '9') ) continue;
    unsigned long pie_l = strtoul(ent_u->d_name, &end_c, 10);
    if ( (0 == strncmp(end_c, ".m4s", 4)) &&
         ((pie_l < low_w) || (pie_l > hig_w)) )
    {
      c3_c pax_c[2048];
      snprintf(pax_c, sizeof(pax_c), "%s/%s", tok_u->dir_c, ent_u->d_name);
      unlink(pax_c);
    }
  }
  closedir(dir_u);
}

/* _med_run_start(): convert [tok_u] from piece [beg_w] on.
**
**   every run cuts at the same times and numbers its frames from the start
**   of the film, so pieces from two runs fit together.
*/
static c3_t
_med_run_start(u3_media* med_u, _med_tok* tok_u, c3_w beg_w)
{
  c3_c ssk_c[24], src_c[2100], aud_c[24], sca_c[40], num_c[24], ini_c[40];
  c3_c lis_c[2100];
  c3_c* arg_c[80];
  c3_w  i_w = 0;

  snprintf(ssk_c, sizeof(ssk_c), "%" PRIu64, (c3_d)beg_w * (_MED_PIECE_MS / 1000u));
  snprintf(src_c, sizeof(src_c), "file:%s", tok_u->src_c);
  snprintf(aud_c, sizeof(aud_c), "0:a:%" PRIc3_w "?", tok_u->aud_w);
  snprintf(sca_c, sizeof(sca_c), "scale=-2:%" PRIc3_w, tok_u->hei_w);
  snprintf(num_c, sizeof(num_c), "%" PRIc3_w, beg_w);
  snprintf(ini_c, sizeof(ini_c), "init-%" PRIc3_w ".mp4", beg_w);
  snprintf(lis_c, sizeof(lis_c), "%s/run.m3u8", tok_u->dir_c);

  //  ffmpeg reads -hls_segment_filename as a printf pattern, and does not
  //  take %% in it. so the segment name is relative, and ffmpeg runs in the
  //  folder, where a % in the pier path cannot reach it.
  //

#define _ARG(...) do {                                                      \
    c3_c* lis[] = { __VA_ARGS__ };                                          \
    for ( size_t j = 0; j < sizeof(lis) / sizeof(*lis); j++ ) {             \
      arg_c[i_w++] = lis[j];                                                \
    }                                                                       \
  } while (0)

  _ARG("ffmpeg", "-nostdin", "-v", "fatal", "-ss", ssk_c, "-copyts",
       "-protocol_whitelist", "file", "-format_whitelist", _MED_FORMATS,
       "-i", src_c, "-map", "0:v:0", "-map", aud_c, "-sn", "-dn");
  if ( tok_u->hei_w ) _ARG("-vf", sca_c);
  //  no B-frames, or a new run is a few frames off the last one
  //
  _ARG("-c:v", "libx264", "-preset", "veryfast", "-crf", "23", "-bf", "0",
       "-pix_fmt", "yuv420p", "-sc_threshold", "0",
       "-force_key_frames", "expr:gte(t,n_forced*6)",
       "-c:a", "aac", "-ac", "2", "-b:a", "160k");
  _ARG("-f", "hls", "-hls_time", "6", "-hls_playlist_type", "event",
       "-hls_segment_type", "fmp4",
       "-hls_segment_options", "movflags=+frag_discont",
       "-start_number", num_c, "-hls_fmp4_init_filename", ini_c,
       "-hls_segment_filename", "%d.m4s",
       "-hls_flags", "temp_file+independent_segments", lis_c, NULL);
#undef _ARG
  u3_assert( i_w <= (sizeof(arg_c) / sizeof(*arg_c)) );

  //  what an older run made from here on would look like this run's work
  //
  _med_prune(tok_u, 0, beg_w ? beg_w - 1u : 0);
  if ( 0 == beg_w ) {
    c3_c pax_c[2048];
    snprintf(pax_c, sizeof(pax_c), "%s/0.m4s", tok_u->dir_c);
    unlink(pax_c);
  }

  _med_run* run_u = c3_calloc(sizeof(*run_u));
  run_u->pro_u.data = run_u;
  run_u->med_u = med_u;
  run_u->tok_u = tok_u;
  run_u->beg_w = run_u->nex_w = beg_w;

  uv_stdio_container_t cod_u[3] = {
    { .flags = UV_IGNORE },
    { .flags = UV_IGNORE },
    { .flags = UV_INHERIT_FD, .data.fd = 2 }
  };
  uv_process_options_t ops_u = {
    .exit_cb = _med_run_exit_cb, .file = "ffmpeg", .args = arg_c,
    .cwd = tok_u->dir_c, .stdio = cod_u, .stdio_count = 3
  };
  c3_i err_i = uv_spawn(u3L, &run_u->pro_u, &ops_u);
  if ( err_i ) {
    u3l_log("media: cannot run ffmpeg: %s", uv_strerror(err_i));
    uv_close((uv_handle_t*)&run_u->pro_u, _med_run_close_cb);
    return 0;
  }
  med_u->run_w++;
  tok_u->run_u = run_u;
  return 1;
}

/* _med_tok_free(): forget a link. it must be out of the list.
*/
static void
_med_tok_free(_med_tok* tok_u)
{
  if ( tok_u->run_u ) {
    tok_u->run_u->tok_u = 0;
    tok_u->run_u->dir_c = tok_u->dir_c;
    _med_run_kill(tok_u->run_u);
  }
  else if ( tok_u->dir_c ) {
    _med_rmdir(tok_u->dir_c);
    c3_free(tok_u->dir_c);
  }
  free(tok_u->src_c);
  c3_free(tok_u);
}

/* _med_tok_drop(): unlink and free [tok_u].
*/
static void
_med_tok_drop(u3_media* med_u, _med_tok* tok_u)
{
  _med_tok** pre_u = &med_u->tok_u;
  while ( *pre_u && (*pre_u != tok_u) ) pre_u = &(*pre_u)->nex_u;
  if ( *pre_u ) *pre_u = tok_u->nex_u;
  _med_tok_free(tok_u);
}

static _med_tok*
_med_tok_find(u3_media* med_u, const c3_c* tok_c)
{
  for ( _med_tok* tok_u = med_u->tok_u; tok_u; tok_u = tok_u->nex_u ) {
    if ( 0 == memcmp(tok_c, tok_u->tok_c, 32) ) {
      return (tok_u->exp_d > uv_now(u3L)) ? tok_u : 0;
    }
  }
  return 0;
}

/* _med_reach(): yes if a run that starts at [fro_w] is soon at [pie_w].
*/
static c3_t
_med_reach(c3_w fro_w, c3_w pie_w)
{
  return (pie_w >= fro_w) && (pie_w <= fro_w + _MED_REACH);
}

/* _med_piece(): get piece [pie_w] of [tok_u], or init if it is -1.
**   returns a status to answer with, or 0 to ask again later.
*/
static c3_i
_med_piece(u3_media* med_u, _med_tok* tok_u, c3_ws pie_w)
{
  _med_run* run_u = tok_u->run_u;
  if ( run_u ) _med_run_see(tok_u, run_u);

  if ( pie_w < 0 ) {
    if ( tok_u->ini_t ) return 200;
  }
  else {
    if ( _med_has_piece(tok_u, (c3_w)pie_w) &&
         (!run_u || run_u->kil_t || ((c3_w)pie_w < run_u->nex_w)) )
    {
      return 200;
    }
    if ( tok_u->end_w && ((c3_w)pie_w >= tok_u->end_w) ) return 404;
  }

  //  only the last piece asked for may steer the encoder. a player that
  //  seeks leaves its old request behind, and we may not hear of it. one
  //  run also makes the pieces just after that one.
  //
  c3_w wan_w = tok_u->cur_w;
  if ( (pie_w >= 0) && !_med_reach(wan_w, (c3_w)pie_w) ) return 0;

  if ( run_u ) {
    if ( run_u->kil_t ) return 0;
    if ( (pie_w < 0) ||
         _med_reach(run_u->nex_w, wan_w) )
    {
      return 0;
    }
    _med_run_kill(run_u);
    return 0;
  }
  if ( (tok_u->bad_w >= 2u) &&
       (uv_now(u3L) - tok_u->bad_d < _MED_RETRY_MS) )
  {
    return 502;
  }
  if ( med_u->run_w >= _MED_MAX_RUNS ) return 503;
  if ( c3n == u3_blob_has_room(med_u->pir_u->lob_u) ) return 507;
  if ( !_med_run_start(med_u, tok_u, wan_w) ) return 501;
  return 0;
}

/* serving
*/

static void
_med_headers(h2o_req_t* rec_u)
{
  h2o_add_header(&rec_u->pool, &rec_u->res.headers, H2O_TOKEN_CACHE_CONTROL,
                 NULL, H2O_STRLIT("private, no-store"));
  h2o_add_header_by_str(&rec_u->pool, &rec_u->res.headers,
                        H2O_STRLIT("x-content-type-options"), 0, NULL,
                        H2O_STRLIT("nosniff"));
  h2o_add_header_by_str(&rec_u->pool, &rec_u->res.headers,
                        H2O_STRLIT("referrer-policy"), 0, NULL,
                        H2O_STRLIT("no-referrer"));
}

/* _med_answer(): send a finished piece, or the reason there is none.
*/
static void
_med_answer(h2o_req_t* rec_u, _med_tok* tok_u, c3_ws pie_w, c3_i sas_i)
{
  if ( 200 == sas_i ) {
    c3_c pax_c[2048];
    if ( pie_w < 0 ) {
      snprintf(pax_c, sizeof(pax_c), "%s/init-%" PRIc3_w ".mp4",
               tok_u->dir_c, tok_u->ini_w);
    }
    else {
      snprintf(pax_c, sizeof(pax_c), "%s/%" PRIc3_ws ".m4s",
               tok_u->dir_c, pie_w);
    }
    _med_headers(rec_u);
    if ( 0 == h2o_file_send(rec_u, 200, "OK", pax_c,
                            h2o_iovec_init(H2O_STRLIT("video/mp4")), 0) )
    {
      return;
    }
    rec_u->res.headers.size = 0;
    sas_i = 404;
  }
  const c3_c* why_c = (404 == sas_i) ? "no such piece"
                    : (501 == sas_i) ? "ffmpeg is not installed"
                    : (502 == sas_i) ? "ffmpeg cannot convert this"
                    : (503 == sas_i) ? "too many conversions"
                    : (507 == sas_i) ? "disk is nearly full" : "timed out";
  h2o_send_error_generic(rec_u, sas_i, "Media Error", why_c, 0);
}

static void
_med_guard_cb(void* ptr_v)
{
  _med_wait* wat_u = *(_med_wait**)ptr_v;
  if ( wat_u ) {
    wat_u->rec_u = 0;
    wat_u->grd_u = 0;
  }
}

/* _med_want(): answer for a piece now, or when it is ready.
*/
static void
_med_want(u3_media* med_u, h2o_req_t* rec_u, _med_tok* tok_u, c3_ws pie_w)
{
  //  a player may ask for a few pieces at once. while no run is going, the
  //  next one starts at the first of them, or that one is never made
  //
  if ( pie_w >= 0 ) {
    _med_run* run_u = tok_u->run_u;
    if ( (run_u && !run_u->kil_t) || !_med_reach(tok_u->cur_w, (c3_w)pie_w) ||
         _med_has_piece(tok_u, tok_u->cur_w) )
    {
      tok_u->cur_w = (c3_w)pie_w;
    }
  }

  c3_i sas_i = _med_piece(med_u, tok_u, pie_w);
  if ( sas_i ) {
    _med_answer(rec_u, tok_u, pie_w, sas_i);
    return;
  }
  _med_wait* wat_u = c3_calloc(sizeof(*wat_u));
  wat_u->rec_u = rec_u;
  wat_u->pie_w = pie_w;
  wat_u->end_d = uv_now(u3L) + _MED_WAIT_MS;
  memcpy(wat_u->tok_c, tok_u->tok_c, sizeof(wat_u->tok_c));
  wat_u->grd_u  = h2o_mem_alloc_shared(&rec_u->pool, sizeof(void*), _med_guard_cb);
  *wat_u->grd_u = wat_u;
  wat_u->nex_u  = med_u->wat_u;
  med_u->wat_u  = wat_u;
  _med_tick_on(med_u);
}

/* _med_tick_cb(): answer who can be answered, then tend to the encoders.
*/
static void
_med_tick_cb(uv_timer_t* tim_u)
{
  u3_media* med_u = tim_u->data;
  c3_d      now_d = uv_now(u3L);

  _med_wait* old_u = med_u->wat_u;
  med_u->wat_u = 0;
  while ( old_u ) {
    _med_wait* wat_u = old_u;
    old_u = wat_u->nex_u;

    _med_tok* tok_u = wat_u->rec_u ? _med_tok_find(med_u, wat_u->tok_c) : 0;
    c3_i      sas_i = !tok_u ? 404 : _med_piece(med_u, tok_u, wat_u->pie_w);
    if ( (0 == sas_i) && (now_d >= wat_u->end_d) ) sas_i = 504;

    if ( wat_u->rec_u && (0 == sas_i) ) {
      tok_u->use_d = now_d;
      wat_u->nex_u = med_u->wat_u;
      med_u->wat_u = wat_u;
      continue;
    }
    h2o_req_t* rec_u = wat_u->rec_u;
    c3_ws      pie_w = wat_u->pie_w;
    if ( wat_u->grd_u ) *wat_u->grd_u = 0;
    c3_free(wat_u);
    if ( rec_u ) _med_answer(rec_u, tok_u, pie_w, sas_i);
  }

  c3_t       liv_t = 0;
  _med_tok** pre_u = &med_u->tok_u;
  while ( *pre_u ) {
    _med_tok* tok_u = *pre_u;
    if ( tok_u->exp_d <= now_d ) {
      *pre_u = tok_u->nex_u;
      _med_tok_free(tok_u);
      continue;
    }
    _med_run* run_u = tok_u->run_u;
    if ( run_u && !run_u->kil_t ) {
      _med_run_see(tok_u, run_u);
      if ( now_d - tok_u->use_d > _MED_IDLE_MS ) {
        _med_run_kill(run_u);
      }
      else {
        //  ponytail: if we crash with an encoder stopped, it stays stopped
        //  until something kills it. put it in a cgroup if that matters.
        //
        c3_t far_t = run_u->nex_w > tok_u->cur_w + _MED_AHEAD;
        if ( far_t != run_u->sop_t ) {
          run_u->sop_t = far_t;
          uv_process_kill(&run_u->pro_u, far_t ? SIGSTOP : SIGCONT);
        }
        if ( tok_u->cur_w > _MED_BEHIND ) {
          _med_prune(tok_u, tok_u->cur_w - _MED_BEHIND, c3_w_max);
        }
      }
    }
    if ( _MED_HLS == tok_u->kin_e ) liv_t = 1;
    pre_u = &tok_u->nex_u;
  }

  if ( !liv_t && !med_u->wat_u ) {
    med_u->tik_t = 0;
    uv_timer_stop(&med_u->tim_u);
  }
}

static void
_med_send_list(h2o_req_t* rec_u, const _med_tok* tok_u)
{
  c3_d     las_d;
  c3_w     num_w = u3_media_pieces(tok_u->mil_d, &las_d);
  _med_buf buf_u = {0};
  _buf_fmt(&buf_u, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:7\n"
                   "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-INDEPENDENT-SEGMENTS\n"
                   "#EXT-X-MAP:URI=\"init.mp4\"\n");
  for ( c3_w i_w = 0; i_w < num_w; i_w++ ) {
    c3_d mil_d = (i_w + 1u == num_w) ? las_d : _MED_PIECE_MS;
    _buf_fmt(&buf_u, "#EXTINF:%" PRIu64 ".%03" PRIu64 ",\n%" PRIc3_w ".m4s\n",
             mil_d / 1000u, mil_d % 1000u, i_w);
  }
  _buf_fmt(&buf_u, "#EXT-X-ENDLIST\n");
  _med_headers(rec_u);
  h2o_add_header(&rec_u->pool, &rec_u->res.headers, H2O_TOKEN_CONTENT_TYPE,
                 NULL, H2O_STRLIT("application/vnd.apple.mpegurl"));
  rec_u->res.status = 200;
  rec_u->res.reason = "OK";
  rec_u->res.content_length = buf_u.len_i;
  h2o_send_inline(rec_u, buf_u.str_c, buf_u.len_i);
  c3_free(buf_u.str_c);
}

/* u3_media_http(): answer GET or HEAD /~_~/media/<token>...
*/
void
u3_media_http(u3_pier* pir_u, h2o_req_t* rec_u)
{
  u3_media*   med_u  = pir_u ? pir_u->med_u : 0;
  h2o_iovec_t pax_u  = rec_u->path_normalized;
  c3_o        hed_o  = h2o_memis(rec_u->method.base, rec_u->method.len,
                                 H2O_STRLIT("HEAD")) ? c3y : c3n;
  const size_t pre_i = sizeof("/~_~/media/") - 1u;
  _med_tok*   tok_u  = 0;
  c3_c        sub_c[32] = {0};

  if ( (c3n == hed_o) &&
       !h2o_memis(rec_u->method.base, rec_u->method.len, H2O_STRLIT("GET")) )
  {
    h2o_send_error_generic(rec_u, 405, "Method Not Allowed", "GET only", 0);
    return;
  }
  if ( med_u && (pax_u.len >= pre_i + 32u) &&
       (pax_u.len < pre_i + 32u + sizeof(sub_c)) )
  {
    tok_u = _med_tok_find(med_u, pax_u.base + pre_i);
    memcpy(sub_c, pax_u.base + pre_i + 32u, pax_u.len - pre_i - 32u);
  }
  if ( !tok_u ) goto none;
  tok_u->use_d = uv_now(u3L);

  if ( _MED_HLS != tok_u->kin_e ) {
    if ( sub_c[0] ) goto none;
    if ( _MED_FILE == tok_u->kin_e ) {
      h2o_add_header(&rec_u->pool, &rec_u->res.headers,
                     H2O_TOKEN_CACHE_CONTROL, NULL,
                     H2O_STRLIT("private, no-store"));
      u3_http_blob_send(rec_u, pir_u->lob_u, tok_u->rot_y, tok_u->typ_c);
      return;
    }
    u3_bwire* bwi_u = u3_bwire_live(pir_u);
    if ( !bwi_u ) goto none;
    u3_bwire_http_get_stream(pir_u, bwi_u, rec_u, tok_u->xfr_d, hed_o,
                             tok_u->typ_c);
    return;
  }

  if ( 0 == strcmp(sub_c, "/index.m3u8") ) {
    _med_send_list(rec_u, tok_u);
    return;
  }
  if ( 0 == strcmp(sub_c, "/init.mp4") ) {
    _med_want(med_u, rec_u, tok_u, -1);
    return;
  }
  {
    c3_c* end_c;
    c3_d  las_d;
    if ( ('/' == sub_c[0]) && (sub_c[1] >= '0') && (sub_c[1] <= '9') ) {
      unsigned long pie_l = strtoul(sub_c + 1, &end_c, 10);
      if ( (0 == strcmp(end_c, ".m4s")) &&
           (pie_l < u3_media_pieces(tok_u->mil_d, &las_d)) )
      {
        _med_want(med_u, rec_u, tok_u, (c3_ws)pie_l);
        return;
      }
    }
  }

none:
  h2o_send_error_404(rec_u, "Not Found", "no such media", 0);
}

/* ops
*/

/* _med_video(): yes if [nam_c] ends in an extension the agent plays.
**   it keeps the same set as the agent, so that posters and subtitles do not
**   use up the room in a listing.
*/
static c3_t
_med_video(const c3_c* nam_c)
{
  static const c3_c* ext_c[] = {
    "mp4", "m4v", "mkv", "webm", "mov", "avi", "ts", "m2ts", "mpg", "mpeg",
    "wmv", "flv"
  };
  const c3_c* dot_c = strrchr(nam_c, '.');
  if ( !dot_c ) return 0;
  for ( c3_w i_w = 0; i_w < (sizeof(ext_c) / sizeof(*ext_c)); i_w++ ) {
    if ( 0 == strcasecmp(dot_c + 1, ext_c[i_w]) ) return 1;
  }
  return 0;
}

static void
_med_op_list(const c3_c* pax_c, u3_media_reply_f fun_f, void* ptr_v)
{
  _med_buf buf_u = {0};
  c3_w     num_w = 0;

  if ( !*pax_c ) {
    _buf_fmt(&buf_u, "{\"path\":\"\",\"entries\":[");
    for ( c3_w i_w = 0; i_w < u3_Host.ops_u.med_w; i_w++ ) {
      if ( !_med_plain(u3_Host.ops_u.med_c[i_w]) ) continue;
      if ( num_w++ ) _buf_mem(&buf_u, ",", 1);
      _buf_fmt(&buf_u, "{\"dir\":true,\"size\":0,\"name\":");
      _buf_str(&buf_u, u3_Host.ops_u.med_c[i_w]);
      _buf_mem(&buf_u, "}", 1);
    }
    _buf_fmt(&buf_u, "]}");
    _med_give(fun_f, ptr_v, &buf_u);
    return;
  }

  //  ponytail: reads the folder on the main thread. use uv_fs_scandir if a
  //  slow network disk makes the ship stutter.
  //
  c3_c* dir_c = _med_real(pax_c);
  DIR*  dir_u = dir_c ? opendir(dir_c) : 0;
  if ( !dir_u ) {
    free(dir_c);
    _med_say(fun_f, ptr_v, 404, "no such folder");
    return;
  }
  _buf_fmt(&buf_u, "{\"path\":");
  _buf_str(&buf_u, dir_c);
  _buf_fmt(&buf_u, ",\"entries\":[");
  //  [mor_t]: the listing is not whole, so the agent must not delete what it
  //  did not see. [ski_w]: names that cannot be listed (not UTF-8), which
  //  the agent may only report.
  //
  c3_t           mor_t = 0;
  c3_w           ski_w = 0;
  struct dirent* ent_u;
  while ( 1 ) {
    c3_c        sub_c[4096];
    struct stat sat_u;
    if ( num_w >= _MED_MAX_LIST ) {
      mor_t = 1;
      break;
    }
    errno = 0;
    if ( !(ent_u = readdir(dir_u)) ) {
      if ( 0 != errno ) mor_t = 1;
      break;
    }
    if ( '.' == ent_u->d_name[0] ) continue;
    if ( !_med_plain(ent_u->d_name) ) {
      ski_w++;
      continue;
    }
    snprintf(sub_c, sizeof(sub_c), "%s/%s", dir_c, ent_u->d_name);
    if ( 0 != stat(sub_c, &sat_u) ) {
      //  a dangling link may be a film on a drive that is not mounted. only
      //  an entry that has gone since readdir is harmless.
      //
      struct stat lat_u;
      if ( (0 == lstat(sub_c, &lat_u)) || (ENOENT != errno) ) mor_t = 1;
      continue;
    }
    if ( !( S_ISDIR(sat_u.st_mode) ||
            (S_ISREG(sat_u.st_mode) && _med_video(ent_u->d_name)) ) )
    {
      continue;
    }
    if ( num_w++ ) _buf_mem(&buf_u, ",", 1);
    _buf_fmt(&buf_u, "{\"dir\":%s,\"size\":%" PRIu64 ",\"name\":",
             S_ISDIR(sat_u.st_mode) ? "true" : "false",
             S_ISDIR(sat_u.st_mode) ? (c3_d)0 : (c3_d)sat_u.st_size);
    _buf_str(&buf_u, ent_u->d_name);
    _buf_mem(&buf_u, "}", 1);
  }
  _buf_fmt(&buf_u, "],\"more\":%s,\"skipped\":%" PRIc3_w "}",
           mor_t ? "true" : "false", ski_w);
  closedir(dir_u);
  free(dir_c);
  _med_give(fun_f, ptr_v, &buf_u);
}

static void
_med_link_work_cb(uv_work_t* wok_u)
{
  _med_link* lin_u = wok_u->data;
  lin_u->ok_o = u3_blob_link(lin_u->lob_u, lin_u->src_c, &lin_u->med_u->hal_t,
                             _med_under, lin_u->rot_y, &lin_u->len_d);
}

static void _med_link_after_cb(uv_work_t* wok_u, c3_i sas_i);

/* _med_link_next(): hash the next file. one at a time, since the worker
**   threads also read for everyone who is watching.
*/
static void
_med_link_next(u3_media* med_u)
{
  while ( med_u->lin_u ) {
    _med_link* lin_u = med_u->lin_u;
    if ( !med_u->hal_t &&
         (0 == uv_queue_work(u3L, &lin_u->wok_u, _med_link_work_cb,
                             _med_link_after_cb)) )
    {
      return;
    }
    med_u->lin_u = lin_u->nex_u;
    if ( !med_u->hal_t ) _med_say(lin_u->fun_f, lin_u->ptr_v, 500, "no worker");
    u3_blob_close(lin_u->lob_u);
    free(lin_u->src_c);
    c3_free(lin_u);
  }
}

static void
_med_link_after_cb(uv_work_t* wok_u, c3_i sas_i)
{
  _med_link* lin_u = wok_u->data;
  u3_media*  med_u = lin_u->med_u;
  med_u->lin_u = lin_u->nex_u;

  if ( !med_u->hal_t ) {
    if ( (0 != sas_i) || (c3n == lin_u->ok_o) ) {
      _med_say(lin_u->fun_f, lin_u->ptr_v, 422, "cannot link that file");
    }
    else {
      c3_c     hex_c[65];
      _med_buf buf_u = {0};
      u3_blob_hex(lin_u->rot_y, hex_c);
      _buf_fmt(&buf_u, "{\"root\":\"%s\",\"len\":%" PRIu64 "}", hex_c, lin_u->len_d);
      _med_give(lin_u->fun_f, lin_u->ptr_v, &buf_u);
    }
  }
  u3_blob_close(lin_u->lob_u);
  free(lin_u->src_c);
  c3_free(lin_u);
  _med_link_next(med_u);
}

static void
_med_op_link(u3_media* med_u, const c3_c* pax_c,
             u3_media_reply_f fun_f, void* ptr_v)
{
  c3_c* src_c = _med_real(pax_c);
  if ( !src_c ) {
    _med_say(fun_f, ptr_v, 404, "no such file");
    return;
  }
  _med_link* lin_u = c3_calloc(sizeof(*lin_u));
  lin_u->wok_u.data = lin_u;
  lin_u->med_u = med_u;
  lin_u->lob_u = med_u->pir_u->lob_u;
  lin_u->src_c = src_c;
  lin_u->fun_f = fun_f;
  lin_u->ptr_v = ptr_v;
  u3_blob_ref(lin_u->lob_u);

  _med_link** end_u = &med_u->lin_u;
  while ( *end_u ) end_u = &(*end_u)->nex_u;
  *end_u = lin_u;
  if ( med_u->lin_u == lin_u ) _med_link_next(med_u);
}

static void
_med_probe_close_cb(uv_handle_t* han_u)
{
  _med_probe* pob_u = han_u->data;
  if ( 0 == --pob_u->opn_w ) {
    c3_free(pob_u->buf_c);
    c3_free(pob_u);
  }
}

static void
_med_probe_done(_med_probe* pob_u)
{
  if ( pob_u->don_t || !pob_u->end_t || !pob_u->eof_t ) return;
  pob_u->don_t = 1;
  if ( !pob_u->med_u->hal_t ) {
    if ( pob_u->bad_t || (0 == pob_u->len_i) ) {
      _med_say(pob_u->fun_f, pob_u->ptr_v, 422, "cannot read that file");
    }
    else {
      pob_u->fun_f(pob_u->ptr_v, 200, pob_u->buf_c, pob_u->len_i);
    }
  }
  uv_close((uv_handle_t*)&pob_u->pro_u, _med_probe_close_cb);
  uv_close((uv_handle_t*)&pob_u->pyp_u, _med_probe_close_cb);
  uv_close((uv_handle_t*)&pob_u->tim_u, _med_probe_close_cb);
}

static void
_med_probe_exit_cb(uv_process_t* pro_u, int64_t cod_i, c3_i sig_i)
{
  _med_probe* pob_u = pro_u->data;
  pob_u->end_t = 1;
  if ( cod_i || sig_i ) pob_u->bad_t = 1;
  _med_probe_done(pob_u);
}

static void
_med_probe_tim_cb(uv_timer_t* tim_u)
{
  _med_probe* pob_u = tim_u->data;
  if ( !pob_u->end_t ) uv_process_kill(&pob_u->pro_u, SIGKILL);
}

static void
_med_probe_alloc_cb(uv_handle_t* han_u, size_t len_i, uv_buf_t* buf_u)
{
  _med_probe* pob_u = han_u->data;
  buf_u->base = pob_u->buf_c + pob_u->len_i;
  buf_u->len  = _MED_MAX_PROBE - pob_u->len_i;
}

static void
_med_probe_read_cb(uv_stream_t* str_u, ssize_t len_i, const uv_buf_t* buf_u)
{
  _med_probe* pob_u = str_u->data;
  if ( len_i > 0 ) {
    pob_u->len_i += (size_t)len_i;
  }
  else if ( len_i < 0 ) {
    //  a full buffer ends up here as ENOBUFS
    //
    if ( UV_EOF != len_i ) {
      pob_u->bad_t = 1;
      if ( !pob_u->end_t ) uv_process_kill(&pob_u->pro_u, SIGKILL);
    }
    uv_read_stop(str_u);
    pob_u->eof_t = 1;
    _med_probe_done(pob_u);
  }
}

static void
_med_op_probe(u3_media* med_u, const c3_y rot_y[32],
              u3_media_reply_f fun_f, void* ptr_v)
{
  c3_c* pax_c = _med_blob(med_u, rot_y);
  if ( !pax_c ) {
    _med_say(fun_f, ptr_v, 404, "no such blob");
    return;
  }
  c3_c src_c[4200];
  snprintf(src_c, sizeof(src_c), "file:%s", pax_c);
  free(pax_c);

  c3_c* arg_c[] = {
    "ffprobe", "-v", "fatal", "-protocol_whitelist", "file",
    "-format_whitelist", _MED_FORMATS, "-print_format", "json=compact=1",
    "-show_entries",
    "format=format_name,duration,bit_rate:"
    "stream=index,codec_type,codec_name,profile,level,pix_fmt,width,height,"
    "channels,color_transfer:stream_tags=language,title:"
    "stream_disposition=default,forced,attached_pic",
    "-i", src_c, NULL
  };

  _med_probe* pob_u = c3_calloc(sizeof(*pob_u));
  pob_u->med_u = med_u;
  pob_u->fun_f = fun_f;
  pob_u->ptr_v = ptr_v;
  pob_u->buf_c = c3_malloc(_MED_MAX_PROBE);
  pob_u->opn_w = 3;
  pob_u->pro_u.data = pob_u->pyp_u.data = pob_u->tim_u.data = pob_u;
  uv_pipe_init(u3L, &pob_u->pyp_u, 0);
  uv_timer_init(u3L, &pob_u->tim_u);

  uv_stdio_container_t cod_u[3] = {
    { .flags = UV_IGNORE },
    { .flags = UV_CREATE_PIPE | UV_WRITABLE_PIPE,
      .data.stream = (uv_stream_t*)&pob_u->pyp_u },
    { .flags = UV_IGNORE }
  };
  uv_process_options_t ops_u = {
    .exit_cb = _med_probe_exit_cb, .file = "ffprobe", .args = arg_c,
    .stdio = cod_u, .stdio_count = 3
  };
  if ( 0 != uv_spawn(u3L, &pob_u->pro_u, &ops_u) ) {
    pob_u->don_t = 1;
    uv_close((uv_handle_t*)&pob_u->pro_u, _med_probe_close_cb);
    uv_close((uv_handle_t*)&pob_u->pyp_u, _med_probe_close_cb);
    uv_close((uv_handle_t*)&pob_u->tim_u, _med_probe_close_cb);
    _med_say(fun_f, ptr_v, 501, "ffmpeg is not installed");
    return;
  }
  uv_timer_start(&pob_u->tim_u, _med_probe_tim_cb, _MED_WAIT_MS, 0);
  uv_read_start((uv_stream_t*)&pob_u->pyp_u, _med_probe_alloc_cb, _med_probe_read_cb);
}

/* _med_op_open(): make a link to a film.
*/
static void
_med_op_open(u3_media* med_u, const c3_c* bod_c, size_t len_i,
             u3_media_reply_f fun_f, void* ptr_v)
{
  c3_c hex_c[65] = {0}, typ_c[64] = {0};
  c3_d xfr_d = 0, ttl_d = 3600, mil_d = 0, beg_d = 0, hei_d = 0, aud_d = 0;
  u3_bwire_jfield fed_u[] = {
    { "root",   U3_BWIRE_JF_STR, c3n, hex_c, sizeof(hex_c), NULL },
    { "type",   U3_BWIRE_JF_STR, c3n, typ_c, sizeof(typ_c), NULL },
    { "xfer",   U3_BWIRE_JF_U64, c3n, NULL,  0,             &xfr_d },
    { "ttl",    U3_BWIRE_JF_U64, c3n, NULL,  0,             &ttl_d },
    { "ms",     U3_BWIRE_JF_U64, c3n, NULL,  0,             &mil_d },
    { "start",  U3_BWIRE_JF_U64, c3n, NULL,  0,             &beg_d },
    { "height", U3_BWIRE_JF_U64, c3n, NULL,  0,             &hei_d },
    { "audio",  U3_BWIRE_JF_U64, c3n, NULL,  0,             &aud_d },
  };
  c3_t hls_t, bad_t = (c3n == u3_bwire_parse_json_obj(bod_c, len_i, fed_u, 8u));
  hls_t = (c3y == fed_u[4].sen_o);
  c3_t pul_t = (c3y == fed_u[2].sen_o);

  c3_y rot_y[32] = {0};
  if ( !bad_t ) {
    bad_t = (0 == ttl_d) || (ttl_d > _MED_MAX_TTL) ||
            (pul_t == (c3y == fed_u[0].sen_o)) || (pul_t && hls_t) ||
            (!pul_t && (c3n == u3_blob_unhex(hex_c, rot_y))) ||
            (!hls_t && (c3n == u3_bwire_mime_safe(typ_c))) ||
            //  four days is longer than any film, and keeps the list small
            (hls_t && ((0 == mil_d) || (mil_d > 345600000u) ||
                       (beg_d >= mil_d) || (hei_d > 4320u) || (hei_d & 1u) ||
                       (aud_d > 63u)));
  }
  if ( bad_t ) {
    _med_say(fun_f, ptr_v, 400, "bad open request");
    return;
  }

  c3_c* src_c = 0;
  if ( !pul_t && !(src_c = _med_blob(med_u, rot_y)) ) {
    _med_say(fun_f, ptr_v, 404, "no such blob");
    return;
  }

  _med_tok* tok_u = c3_calloc(sizeof(*tok_u));
  c3_h      rad_h[16];
  c3_rand(rad_h);
  u3_blob_hex_bytes((c3_y*)rad_h, 16, tok_u->tok_c);
  tok_u->kin_e = hls_t ? _MED_HLS : pul_t ? _MED_PULL : _MED_FILE;
  tok_u->use_d = uv_now(u3L);
  tok_u->exp_d = tok_u->use_d + ttl_d * 1000u;
  tok_u->xfr_d = xfr_d;
  tok_u->src_c = src_c;
  memcpy(tok_u->rot_y, rot_y, 32);
  memcpy(tok_u->typ_c, typ_c, sizeof(typ_c));

  if ( hls_t ) {
    c3_c dir_c[2048];
    snprintf(dir_c, sizeof(dir_c), "%s/%s", med_u->tmp_c, tok_u->tok_c);
    tok_u->dir_c = strdup(dir_c);
    tok_u->mil_d = mil_d;
    tok_u->hei_w = (c3_w)hei_d;
    tok_u->aud_w = (c3_w)aud_d;
    c3_d las_d;
    tok_u->cur_w = c3_min((c3_w)(beg_d / _MED_PIECE_MS),
                          u3_media_pieces(mil_d, &las_d) - 1u);
    mkdir(med_u->tmp_c, 0700);
    if ( 0 != mkdir(dir_c, 0700) ) {
      _med_tok_free(tok_u);
      _med_say(fun_f, ptr_v, 500, "cannot make a folder");
      return;
    }
  }

  //  full: drop the link that was used longest ago
  //
  {
    c3_w      num_w = 0;
    _med_tok* old_u = 0;
    for ( _med_tok* t_u = med_u->tok_u; t_u; t_u = t_u->nex_u ) {
      num_w++;
      if ( !old_u || (t_u->use_d < old_u->use_d) ) old_u = t_u;
    }
    if ( num_w >= _MED_MAX_TOKENS ) _med_tok_drop(med_u, old_u);
  }
  tok_u->nex_u = med_u->tok_u;
  med_u->tok_u = tok_u;
  if ( hls_t ) _med_tick_on(med_u);

  _med_buf buf_u = {0};
  _buf_fmt(&buf_u, "{\"token\":\"%s\",\"url\":\"/~_~/media/%s%s\",\"ttl\":%" PRIu64 "}",
           tok_u->tok_c, tok_u->tok_c, hls_t ? "/index.m3u8" : "", ttl_d);
  _med_give(fun_f, ptr_v, &buf_u);
}

/* _med_op_grant(): let ship [peer] pull [root].
*/
static void
_med_op_grant(u3_media* med_u, const c3_c* bod_c, size_t len_i,
              u3_media_reply_f fun_f, void* ptr_v)
{
  c3_c hex_c[65] = {0}, per_c[128] = {0};
  c3_d ryf_d = 0, ttl_d = 3600, per_d[2];
  c3_y rot_y[32];
  u3_bwire_jfield fed_u[] = {
    { "root", U3_BWIRE_JF_STR, c3n, hex_c, sizeof(hex_c), NULL },
    { "peer", U3_BWIRE_JF_STR, c3n, per_c, sizeof(per_c), NULL },
    { "rift", U3_BWIRE_JF_U64, c3n, NULL,  0,             &ryf_d },
    { "ttl",  U3_BWIRE_JF_U64, c3n, NULL,  0,             &ttl_d },
  };
  //  the agent can scry the rift, so it must be given
  //
  if ( (c3n == u3_bwire_parse_json_obj(bod_c, len_i, fed_u, 4u)) ||
       (c3n == u3_blob_unhex(hex_c, rot_y)) || (c3n == fed_u[2].sen_o) ||
       (c3n == u3_bwire_parse_ship(per_c, per_d)) ||
       (ryf_d > UINT32_MAX) || (0 == ttl_d) || (ttl_d > _MED_MAX_TTL) )
  {
    _med_say(fun_f, ptr_v, 400, "bad grant request");
    return;
  }
  u3_bwire* bwi_u = u3_bwire_live(med_u->pir_u);
  c3_c*     pax_c = _med_blob(med_u, rot_y);
  if ( !bwi_u || !pax_c ) {
    free(pax_c);
    _med_say(fun_f, ptr_v, bwi_u ? 404 : 503, bwi_u ? "no such blob" : "no blob wire");
    return;
  }
  free(pax_c);

  u3_bwire_grant_out out_u;
  u3_bwire_err_e     err_e = U3_BWIRE_OK;
  if ( c3n == u3_bwire_grant(bwi_u, rot_y, per_d, (c3_h)ryf_d, (c3_h)ttl_d,
                             &out_u, &err_e) )
  {
    _med_say(fun_f, ptr_v, (U3_BWIRE_ERR_LIMIT == err_e) ? 429 : 500,
             u3_bwire_err_str(err_e));
    return;
  }
  c3_c     gid_c[33], tik_c[65];
  _med_buf buf_u = {0};
  u3_blob_hex_bytes(out_u.grant_id, 16u, gid_c);
  u3_blob_hex_bytes(out_u.ticket,   32u, tik_c);
  _buf_fmt(&buf_u, "{\"grant_id\":\"%s\",\"ticket\":\"%s\",\"root\":\"%s\","
                   "\"len\":%" PRIu64 ",\"expires_ms\":%" PRIu64 "}",
           gid_c, tik_c, hex_c, out_u.len_d, out_u.expires_ms);
  _med_give(fun_f, ptr_v, &buf_u);
}

static void
_med_op_pull(u3_media* med_u, const c3_c* bod_c, size_t len_i,
             u3_media_reply_f fun_f, void* ptr_v)
{
  u3_bwire*         bwi_u = u3_bwire_live(med_u->pir_u);
  u3_bwire_pull_req req_u;
  if ( !bwi_u ) {
    _med_say(fun_f, ptr_v, 503, "no blob wire");
    return;
  }
  const c3_c* bad_c = u3_bwire_parse_pull(bod_c, len_i, &req_u);
  if ( bad_c ) {
    _med_say(fun_f, ptr_v, 400, bad_c);
    return;
  }
  u3_bwire_err_e err_e = U3_BWIRE_OK;
  c3_d           xfr_d = u3_bwire_pull(bwi_u, &req_u, &err_e);
  OPENSSL_cleanse(req_u.ticket, sizeof(req_u.ticket));
  if ( 0 == xfr_d ) {
    _med_say(fun_f, ptr_v, (U3_BWIRE_ERR_LIMIT == err_e) ? 429 : 500,
             u3_bwire_err_str(err_e));
    return;
  }
  _med_buf buf_u = {0};
  _buf_fmt(&buf_u, "{\"id\":%" PRIu64 "}", xfr_d);
  _med_give(fun_f, ptr_v, &buf_u);
}

/* u3_media_op(): run op [nam_c] with JSON body [bod_c].
*/
void
u3_media_op(u3_pier* pir_u, const c3_c* nam_c,
            const c3_c* bod_c, size_t len_i,
            u3_media_reply_f fun_f, void* ptr_v)
{
  u3_media* med_u = pir_u ? pir_u->med_u : 0;
  if ( !med_u ) {
    _med_say(fun_f, ptr_v, 503, "media is off, start with --media-dir");
    return;
  }
  if ( 0 == strcmp(nam_c, "open") ) {
    _med_op_open(med_u, bod_c, len_i, fun_f, ptr_v);
    return;
  }
  if ( 0 == strcmp(nam_c, "grant") ) {
    _med_op_grant(med_u, bod_c, len_i, fun_f, ptr_v);
    return;
  }
  if ( 0 == strcmp(nam_c, "pull") ) {
    _med_op_pull(med_u, bod_c, len_i, fun_f, ptr_v);
    return;
  }

  c3_c pax_c[4096] = {0}, hex_c[65] = {0}, idc_c[33] = {0};
  c3_c gid_c[33] = {0};
  c3_d xfr_d = 0;
  c3_y rot_y[32], gid_y[16];
  u3_bwire_jfield fed_u[] = {
    { "path",     U3_BWIRE_JF_STR, c3n, pax_c, sizeof(pax_c), NULL },
    { "root",     U3_BWIRE_JF_STR, c3n, hex_c, sizeof(hex_c), NULL },
    { "token",    U3_BWIRE_JF_STR, c3n, idc_c, sizeof(idc_c), NULL },
    { "id",       U3_BWIRE_JF_U64, c3n, NULL,  0,             &xfr_d },
    { "grant_id", U3_BWIRE_JF_STR, c3n, gid_c, sizeof(gid_c), NULL },
  };
  if ( c3n == u3_bwire_parse_json_obj(bod_c, len_i, fed_u, 5u) ) {
    _med_say(fun_f, ptr_v, 400, "bad request");
    return;
  }

  if ( 0 == strcmp(nam_c, "list") ) {
    _med_op_list(pax_c, fun_f, ptr_v);
  }
  else if ( 0 == strcmp(nam_c, "link") ) {
    _med_op_link(med_u, pax_c, fun_f, ptr_v);
  }
  else if ( 0 == strcmp(nam_c, "probe") ) {
    if ( c3n == u3_blob_unhex(hex_c, rot_y) ) {
      _med_say(fun_f, ptr_v, 400, "bad root");
    }
    else _med_op_probe(med_u, rot_y, fun_f, ptr_v);
  }
  else if ( 0 == strcmp(nam_c, "drop") ) {
    //  frees a pulled copy, or a link. never the file a link leads to
    //
    if ( c3n == u3_blob_unhex(hex_c, rot_y) ) {
      _med_say(fun_f, ptr_v, 400, "bad root");
      return;
    }
    u3_blob_del_e del_e = u3_blob_delete(pir_u->lob_u, rot_y);
    if ( U3_BLOB_DEL_OK == del_e ) fun_f(ptr_v, 200, "{}", 2);
    else _med_say(fun_f, ptr_v, (U3_BLOB_DEL_NOT_FOUND == del_e) ? 404 : 409,
                  "not dropped");
  }
  else if ( 0 == strcmp(nam_c, "close") ) {
    _med_tok* tok_u = (32u == strlen(idc_c)) ? _med_tok_find(med_u, idc_c) : 0;
    if ( tok_u ) _med_tok_drop(med_u, tok_u);
    fun_f(ptr_v, 200, "{}", 2);
  }
  else if ( 0 == strcmp(nam_c, "revoke") ) {
    u3_bwire* bwi_u = u3_bwire_live(pir_u);
    if ( (32u != strlen(gid_c)) ||
         (c3n == u3_blob_unhex_bytes(gid_c, gid_y, 16u)) )
    {
      _med_say(fun_f, ptr_v, 400, "bad grant");
      return;
    }
    if ( bwi_u ) u3_bwire_revoke(bwi_u, gid_y);
    fun_f(ptr_v, 200, "{}", 2);
  }
  else if ( 0 == strcmp(nam_c, "xfer") ) {
    u3_bwire*          bwi_u = u3_bwire_live(pir_u);
    u3_bwire_xfer_info inf_u;
    c3_c               out_c[640];
    if ( !bwi_u || (c3n == u3_bwire_get_xfer(bwi_u, xfr_d, &inf_u)) ) {
      _med_say(fun_f, ptr_v, 404, "no such transfer");
      return;
    }
    c3_i num_i = u3_bwire_fmt_xfer(&inf_u, out_c, sizeof(out_c));
    fun_f(ptr_v, 200, out_c, (size_t)num_i);
  }
  else if ( 0 == strcmp(nam_c, "cancel") ) {
    //  stop a pull that is still arriving, and forget what it has
    //
    u3_bwire* bwi_u = u3_bwire_live(pir_u);
    if ( !bwi_u || (c3n == u3_bwire_cancel(bwi_u, xfr_d)) ) {
      _med_say(fun_f, ptr_v, 404, "no such transfer");
    }
    else fun_f(ptr_v, 200, "{}", 2);
  }
  else {
    _med_say(fun_f, ptr_v, 404, "no such op");
  }
}

/* u3_media_start(): begin, if the owner named any folders.
*/
void
u3_media_start(u3_pier* pir_u)
{
#ifndef U3_OS_windows
  if ( !u3_Host.ops_u.med_w || !pir_u->lob_u || pir_u->med_u ) return;

  u3_media* med_u = c3_calloc(sizeof(*med_u));
  c3_c      tmp_c[2048];
  med_u->pir_u = pir_u;
  snprintf(tmp_c, sizeof(tmp_c), "%s/.urb/media", pir_u->pax_c);
  med_u->tmp_c = strdup(tmp_c);
  _med_rmdir(tmp_c);
  uv_timer_init(u3L, &med_u->tim_u);
  med_u->tim_u.data = med_u;
  pir_u->med_u = med_u;

  for ( c3_w i_w = 0; i_w < u3_Host.ops_u.med_w; i_w++ ) {
    u3l_log("media: may serve files under %s", u3_Host.ops_u.med_c[i_w]);
  }
#endif
}

/* u3_media_stop(): end every link and encoder.
*/
void
u3_media_stop(u3_pier* pir_u)
{
  u3_media* med_u = pir_u->med_u;
  if ( !med_u ) return;
  pir_u->med_u = 0;
  med_u->hal_t = 1;

  while ( med_u->tok_u ) _med_tok_drop(med_u, med_u->tok_u);
  while ( med_u->wat_u ) {
    _med_wait* wat_u = med_u->wat_u;
    med_u->wat_u = wat_u->nex_u;
    if ( wat_u->grd_u ) *wat_u->grd_u = 0;
    if ( wat_u->rec_u ) _med_answer(wat_u->rec_u, 0, 0, 504);
    c3_free(wat_u);
  }
  uv_timer_stop(&med_u->tim_u);
  uv_close((uv_handle_t*)&med_u->tim_u, NULL);
  _med_rmdir(med_u->tmp_c);

  //  [med_u] itself is not freed. workers and processes still point at it,
  //  and we are about to exit.
  //
}
