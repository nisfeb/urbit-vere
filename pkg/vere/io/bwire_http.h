/// @file

#ifndef U3_BWIRE_HTTP_H
#define U3_BWIRE_HTTP_H

#include "vere.h"
#include "h2o.h"
#include "blob/wire.h"

#define U3_BWIRE_HTTP_MAX_BODY 8192u

/* u3_bwire_http_is_post_path(): yes iff [nor_u] is a blob-wire JSON POST route.
*/
c3_o
u3_bwire_http_is_post_path(h2o_iovec_t nor_u);

/* u3_bwire_http_accept(): handle owner-auth blob-wire routes under /~_~/blob/.
**   returns c3y if the request was handled, c3n to fall through.
*/
c3_o
u3_bwire_http_accept(u3_pier* pir_u, h2o_req_t* rec_u);

/* u3_bwire_jfield: a field to read from a JSON object.
*/
typedef enum {
  U3_BWIRE_JF_STR = 1,
  U3_BWIRE_JF_U64 = 2,
} u3_bwire_jkind_e;

typedef struct {
  const c3_c*      nam_c;
  u3_bwire_jkind_e knd_e;
  c3_o             sen_o;                     //  set if the field was there
  c3_c*            str_c;
  size_t           cap_i;
  c3_d*            num_d;
} u3_bwire_jfield;

/* u3_bwire_parse_json_obj(): strictly read [cnt_i] fields of a JSON object.
*/
c3_o
u3_bwire_parse_json_obj(const c3_c* doc_c, size_t len_i,
                        u3_bwire_jfield* fds_u, size_t cnt_i);

/* u3_bwire_parse_ship(): read a @p.
*/
c3_o
u3_bwire_parse_ship(const c3_c* str_c, c3_d out_d[2]);

/* u3_bwire_parse_pull(): read a pull request from JSON. returns what is wrong
**   with it, or null. the caller must cleanse the ticket.
*/
const c3_c*
u3_bwire_parse_pull(const c3_c* doc_c, size_t len_i, u3_bwire_pull_req* req_u);

/* u3_bwire_fmt_xfer(): write a transfer's state as JSON.
*/
c3_i
u3_bwire_fmt_xfer(const u3_bwire_xfer_info* inf_u, c3_c* out_c, size_t cap_i);

/* u3_bwire_mime_safe(): allow only non-scriptable media types on ship origin.
*/
c3_o
u3_bwire_mime_safe(const c3_c* typ_c);

/* u3_bwire_live(): the running blob wire of [pir_u], or null.
*/
u3_bwire*
u3_bwire_live(u3_pier* pir_u);

/* u3_bwire_http_get_stream(): serve GET/HEAD of a transfer, as it arrives.
**   [typ_c] is its media type, or null to take it from the query.
*/
void
u3_bwire_http_get_stream(u3_pier* pir_u, u3_bwire* bwi_u,
                         h2o_req_t* rec_u, c3_d id_d, c3_o head_o,
                         const c3_c* typ_c);

#endif /* U3_BWIRE_HTTP_H */
