/// @file

#ifndef U3_MEDIA_H
#define U3_MEDIA_H

#include "vere.h"
#include "h2o.h"

/*  media: play blobs and in-place files for whoever an agent says may watch.
**
**  an agent asks for things by sending an ordinary Iris request to the
**  reserved host below. cttp.c hands it to u3_media_op() and no packet leaves
**  the machine. requests and replies are small JSON, so nothing big enters
**  the event log, and every link and number in a reply is ordinary data that
**  replays as it was.
**
**  bytes go out over /~_~/media/<token>, where the token is 128 random bits
**  that u3_media_op("open") made. a token names one film, expires, and does
**  not outlive the process.
**
**  all of it is off unless --media-dir was given.
*/

#define U3_MEDIA_HOST "media.vere.internal"

/* u3_media_reply_f: the answer to an op. [bod_c] is JSON of [len_i] bytes.
**   never called after u3_media_stop().
*/
typedef void (*u3_media_reply_f)(void* ptr_v, c3_i sas_i,
                                 const c3_c* bod_c, size_t len_i);

/* u3_media_op(): run op [nam_c] with JSON body [bod_c]. calls [fun_f] once,
**   maybe before returning.
*/
void
u3_media_op(u3_pier* pir_u, const c3_c* nam_c,
            const c3_c* bod_c, size_t len_i,
            u3_media_reply_f fun_f, void* ptr_v);

/* u3_media_http(): answer GET or HEAD /~_~/media/<token>...
*/
void
u3_media_http(u3_pier* pir_u, h2o_req_t* rec_u);

/* u3_media_pieces(): how many pieces a film of [mil_d] ms is cut into, and
**   how long the last one is.
*/
c3_w
u3_media_pieces(c3_d mil_d, c3_d* las_d);

/* u3_http_blob_send(): answer with a blob of type [typ_c], ranges and all.
**   in http.c.
*/
void
u3_http_blob_send(h2o_req_t* rec_u, struct _u3_blob* lob_u,
                  const c3_y rot_y[32], const c3_c* typ_c);

#endif /* U3_MEDIA_H */
