/* $SchulteIT: abagnale.c 15281 2025-11-05 06:02:51Z schulte $ */
/* $JDTAUS: abagnale.c 9917 2027-01-02 10:41:18Z schulte $ */

/*
 * Copyright (c) 2018 - 2027 Christian Schulte <cs@schulte.it>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifdef HAVE_HOST_H
#include "host.h"
#endif

#include "abagnale-api.h"

#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#ifndef nitems
#define nitems(_a) (sizeof((_a)) / sizeof((_a)[0]))
#endif

#define TRADE_IS_READY(t) (Numeric_cmp((t)->tp_pc, Numeric_0) > 0)
#define TRADE_SET_READY(t, tp_pc) (Numeric_copy_to((tp_pc), (t)->tp_pc))
#define TRADE_IS_DELETED(t) (Numeric_cmp((t)->tp_pc, Numeric_neg1) == 0)
#define TRADE_SET_DELETED(t) (Numeric_copy_to(Numeric_neg1, (t)->tp_pc))
#define TRADE_IS_ENQUEUED(t) (Numeric_cmp((t)->tp_pc, Numeric_neg2) == 0)
#define TRADE_SET_ENQUEUED(t) (Numeric_copy_to(Numeric_neg2, (t)->tp_pc))
#define TRADE_RESET(t) (Numeric_copy_to(Numeric_0, (t)->tp_pc))

struct worker_ctx {
  void *restrict db;
  const struct Exchange *restrict e;
  struct Market *restrict m;
  const struct MarketConfig *restrict m_cnf;
  struct Queue *restrict market_queue;
  struct thread_group *restrict threads;
  char db_name[DATABASE_CONNECTION_NAME_MAX_LENGTH + 1];
  bool running;
};

struct abag_tls {
  struct candle_string_vars {
    struct Numeric *restrict s;
  } candle_string;
  struct position_state_load_vars {
    struct db_position_state_rec *restrict p_state;
  } position_state_load;
  struct position_state_save_vars {
    struct db_position_state_rec *restrict p_state;
  } position_state_save;
  struct trade_state_load_vars {
    struct Numeric *restrict r0;
    struct db_trade_state_rec *restrict t_state;
  } trade_state_load;
  struct trade_state_save_vars {
    struct db_trade_state_rec *restrict t_state;
  } trade_state_save;
  struct samples_per_nano_vars {
    struct Numeric *restrict size;
    struct Numeric *restrict duration;
  } samples_per_nano;
  struct samples_per_hour_vars {
    struct Numeric *restrict rate;
  } samples_per_hour;
  struct samples_load_vars {
    struct Numeric *restrict now;
    struct Numeric *restrict filter;
    struct db_sample_rec *restrict sample;
  } samples_load;
  struct quote_return_vars {
    struct Numeric *restrict r0;
  } quote_return;
  struct position_pricing_vars {
    struct Numeric *restrict r0;
    struct Numeric *restrict r1;
    struct Numeric *restrict r2;
    struct Numeric *restrict r3;
  } position_pricing;
  struct position_open_vars {
    struct Numeric *restrict csecs;
  } position_open;
  struct position_fill_vars {
    struct Numeric *restrict csecs;
    struct Numeric *restrict dsecs;
    struct Numeric *restrict r0;
  } position_fill;
  struct position_cancel_vars {
    struct Numeric *restrict r0;
  } position_cancel;
  struct position_timeout_vars {
    struct Numeric *restrict age;
    struct Numeric *restrict stats_to;
    struct Numeric *restrict factor_to;
    struct Numeric *restrict total_to;
    struct Numeric *restrict r0;
    struct db_stats_rec *restrict stats;
  } position_timeout;
  struct position_maintain_vars {
    struct Numeric *restrict m;
  } position_maintain;
  struct position_trigger_vars {
    struct Numeric *restrict sr;
  } position_trigger;
  struct position_trade_vars {
    struct Numeric *restrict o_pr;
    struct Numeric *restrict r0;
  } position_trade;
  struct trade_maintain_vars {
    struct Numeric *restrict q_delta;
    struct Numeric *restrict q_costs;
    struct Numeric *restrict q_profit;
  } trade_maintain;
  struct trade_timeout_vars {
    struct Numeric *restrict r0;
  } trade_timeout;
  struct trade_pricing_vars {
    struct Numeric *restrict ef_pc;
    struct Numeric *restrict r0;
  } trade_pricing;
  struct trade_bet_vars {
    struct Numeric *restrict b_avail;
    struct Numeric *restrict q_avail;
    struct Numeric *restrict q_costs;
    struct Numeric *restrict q_ordered;
    struct Numeric *restrict q_fees;
    struct Numeric *restrict r0;
    struct db_balance_rec *restrict hold;
  } trade_bet;
  struct trades_load_vars {
    struct db_trade_rec *restrict trade;
  } trades_load;
};

static struct Map *restrict market_samples;
static struct Map *restrict market_trades;
static struct Map *restrict market_configs;
static tss_t abag_tls_key;
static struct thread_group *restrict worker;
static struct Numeric *restrict ninety_percent_factor;
static struct Queue *restrict trade_volatility_queue;
static _Atomic bool trade_volatility_queue_dequeueing;

int abagnale(int argc, char *argv[]);
static void trade_volatility_enqueue(const struct Exchange *restrict const,
                                     const struct Market *restrict const m,
                                     struct Trade *restrict const);

const struct Algorithm *algorithm_nm(const struct String *restrict const nm) {
  void *const *restrict items = Array_items(algorithms);
  for (size_t i = Array_size(algorithms); i-- > 0;)
    if (String_equals(nm, ((struct Algorithm *)items[i])->nm))
      return items[i];

  return NULL;
}

const struct Algorithm *algorithm_id(const struct String *restrict const id) {
  void *const *restrict items = Array_items(algorithms);
  for (size_t i = Array_size(algorithms); i-- > 0;)
    if (String_equals(id, ((struct Algorithm *)items[i])->id))
      return items[i];

  return NULL;
}

const struct Exchange *exchange_nm(const struct String *restrict const nm) {
  void *const *restrict items = Array_items(exchanges);
  for (size_t i = Array_size(exchanges); i-- > 0;)
    if (String_equals(nm, ((struct Exchange *)items[i])->nm))
      return items[i];

  return NULL;
}

const struct Exchange *exchange_id(const struct String *restrict const id) {
  void *const *restrict items = Array_items(exchanges);
  for (size_t i = Array_size(exchanges); i-- > 0;)
    if (String_equals(id, ((struct Exchange *)items[i])->id))
      return items[i];

  return NULL;
}

struct MarketConfigKey {
  struct String *restrict e_nm;
  struct String *restrict m_nm;
  size_t hc;
};

inline static void *MarketConfigKey_copy(void *restrict const o) {
  struct MarketConfigKey *restrict const k = o;
  struct MarketConfigKey *restrict const c =
      heap_malloc(sizeof(struct MarketConfigKey));

  c->e_nm = String_copy(k->e_nm);
  c->m_nm = String_copy(k->m_nm);
  c->hc = k->hc;
  return c;
}

inline static void MarketConfigKey_delete(void *restrict const o) {
  struct MarketConfigKey *restrict const k = o;
  String_delete(k->e_nm);
  String_delete(k->m_nm);
  heap_free(k);
}

inline static size_t MarketConfigKey_hash(const void *restrict const o) {
  return ((const struct MarketConfigKey *)o)->hc;
}

inline static bool MarketConfigKey_equals(const void *restrict const o1,
                                          const void *restrict const o2) {
  const struct MarketConfigKey *restrict const k1 = o1;
  const struct MarketConfigKey *restrict const k2 = o2;
  return String_equals(k1->e_nm, k2->e_nm) && String_equals(k1->m_nm, k2->m_nm);
}

const struct MapOps *restrict const MarketConfigKeyMapOps = &(struct MapOps){
    .k_copy = MarketConfigKey_copy,
    .k_delete = MarketConfigKey_delete,
    .k_hash = MarketConfigKey_hash,
    .k_equals = MarketConfigKey_equals,
};

const struct MarketConfig *marketconfig(struct String *restrict const e_nm,
                                        struct String *restrict const m_nm) {
  struct MarketConfigKey k = {
      .e_nm = e_nm,
      .m_nm = m_nm,
      .hc = String_hash(e_nm) ^ String_hash(m_nm),
  };

  Map_lock(market_configs);
  struct MarketConfig *restrict m_cnf = Map_get(market_configs, &k);

  if (m_cnf == NULL && !Map_exists(market_configs, &k)) {
    void *const *restrict items = Array_items(cnf->m_cnf);

    for (size_t i = Array_size(cnf->m_cnf); i-- > 0;)
      if (String_equals(e_nm, ((const struct MarketConfig *)items[i])->e_nm) &&
          MarketConfig_matches(items[i], m_nm)) {
        m_cnf = items[i];
        break;
      }

    Map_put(market_configs, &k, m_cnf);
    Map_optimize(market_configs);

    if (m_cnf == NULL)
      wout("%s: %s: No configuration\n", String_chars(e_nm),
           String_chars(m_nm));
    else if (verbose) {
      char *restrict const w_ns = nanos_string(m_cnf->wnanos);
      char *restrict const ret = Numeric_to_char_unscaled(m_cnf->r_amount);

      wout("%s: %s using %s return %s%s window %s\n", String_chars(e_nm),
           String_chars(m_nm), String_chars(m_cnf->a_nm), ret,
           String_chars(m_cnf->r_id), w_ns);

      Numeric_char_free(ret);
      heap_free(w_ns);
    }
  }

  Map_unlock(market_configs);
  return m_cnf;
}

inline static struct worker_ctx *
worker_ctx_fork(struct worker_ctx *restrict const w_ctx) {
  struct worker_ctx *restrict const f_ctx =
      heap_calloc(1, sizeof(struct worker_ctx));

  f_ctx->e = w_ctx->e;
  f_ctx->threads = w_ctx->threads;
  f_ctx->market_queue = w_ctx->market_queue;

  return f_ctx;
}

static struct abag_tls *const abag_tls(void) {
  struct abag_tls *restrict tls = tls_get(abag_tls_key);
  if (tls == NULL) {
    tls = heap_malloc(sizeof(struct abag_tls));
    tls->candle_string.s = Numeric_new();
    tls->position_state_load.p_state =
        heap_malloc(sizeof(struct db_position_state_rec));
    tls->position_state_load.p_state->sl_cnt = Numeric_new();
    tls->position_state_load.p_state->sl_price = Numeric_new();
    tls->position_state_load.p_state->sl_nanos = Numeric_new();
    tls->position_state_load.p_state->sl_samples = Numeric_new();
    tls->position_state_load.p_state->tl_cnt = Numeric_new();
    tls->position_state_load.p_state->tl_price = Numeric_new();
    tls->position_state_load.p_state->tl_nanos = Numeric_new();
    tls->position_state_load.p_state->tl_samples = Numeric_new();
    tls->position_state_load.p_state->tp_cnt = Numeric_new();
    tls->position_state_load.p_state->tp_price = Numeric_new();
    tls->position_state_load.p_state->tp_nanos = Numeric_new();
    tls->position_state_load.p_state->tp_samples = Numeric_new();
    tls->position_state_save.p_state =
        heap_malloc(sizeof(struct db_position_state_rec));
    tls->position_state_save.p_state->sl_cnt = Numeric_new();
    tls->position_state_save.p_state->sl_price = Numeric_new();
    tls->position_state_save.p_state->sl_nanos = Numeric_new();
    tls->position_state_save.p_state->sl_samples = Numeric_new();
    tls->position_state_save.p_state->tl_cnt = Numeric_new();
    tls->position_state_save.p_state->tl_price = Numeric_new();
    tls->position_state_save.p_state->tl_nanos = Numeric_new();
    tls->position_state_save.p_state->tl_samples = Numeric_new();
    tls->position_state_save.p_state->tp_cnt = Numeric_new();
    tls->position_state_save.p_state->tp_price = Numeric_new();
    tls->position_state_save.p_state->tp_nanos = Numeric_new();
    tls->position_state_save.p_state->tp_samples = Numeric_new();
    tls->trade_state_load.r0 = Numeric_new();
    tls->trade_state_load.t_state =
        heap_malloc(sizeof(struct db_trade_state_rec));
    tls->trade_state_load.t_state->fee_pc = Numeric_new();
    tls->trade_state_load.t_state->tp_pc = Numeric_new();
    tls->trade_state_load.t_state->pr_samples = Numeric_new();
    tls->trade_state_save.t_state =
        heap_malloc(sizeof(struct db_trade_state_rec));
    tls->trade_state_save.t_state->fee_pc = Numeric_new();
    tls->trade_state_save.t_state->tp_pc = Numeric_new();
    tls->trade_state_save.t_state->pr_samples = Numeric_new();
    tls->samples_per_nano.size = Numeric_new();
    tls->samples_per_nano.duration = Numeric_new();
    tls->samples_per_hour.rate = Numeric_new();
    tls->samples_load.sample = heap_malloc(sizeof(struct db_sample_rec));
    tls->samples_load.sample->nanos = Numeric_new();
    tls->samples_load.sample->price = Numeric_new();
    tls->samples_load.now = Numeric_new();
    tls->samples_load.filter = Numeric_new();
    tls->quote_return.r0 = Numeric_new();
    tls->position_pricing.r0 = Numeric_new();
    tls->position_pricing.r1 = Numeric_new();
    tls->position_pricing.r2 = Numeric_new();
    tls->position_pricing.r3 = Numeric_new();
    tls->position_open.csecs = Numeric_new();
    tls->position_fill.csecs = Numeric_new();
    tls->position_fill.dsecs = Numeric_new();
    tls->position_fill.r0 = Numeric_new();
    tls->position_cancel.r0 = Numeric_new();
    tls->position_timeout.age = Numeric_new();
    tls->position_timeout.stats_to = Numeric_new();
    tls->position_timeout.factor_to = Numeric_new();
    tls->position_timeout.total_to = Numeric_new();
    tls->position_timeout.r0 = Numeric_new();
    tls->position_timeout.stats = heap_malloc(sizeof(struct db_stats_rec));
    tls->position_timeout.stats->open_min = Numeric_new();
    tls->position_timeout.stats->open_max = Numeric_new();
    tls->position_timeout.stats->open_avg = Numeric_new();
    tls->position_timeout.stats->close_min = Numeric_new();
    tls->position_timeout.stats->close_max = Numeric_new();
    tls->position_timeout.stats->close_avg = Numeric_new();
    tls->position_timeout.stats->candle_min = Numeric_new();
    tls->position_timeout.stats->candle_max = Numeric_new();
    tls->position_timeout.stats->candle_avg = Numeric_new();
    tls->position_maintain.m = Numeric_new();
    tls->position_trigger.sr = Numeric_new();
    tls->position_trade.o_pr = Numeric_new();
    tls->position_trade.r0 = Numeric_new();
    tls->trade_maintain.q_delta = Numeric_new();
    tls->trade_maintain.q_costs = Numeric_new();
    tls->trade_maintain.q_profit = Numeric_new();
    tls->trade_timeout.r0 = Numeric_new();
    tls->trade_pricing.ef_pc = Numeric_new();
    tls->trade_pricing.r0 = Numeric_new();
    tls->trade_bet.hold = heap_malloc(sizeof(struct db_balance_rec));
    tls->trade_bet.hold->b = Numeric_new();
    tls->trade_bet.hold->q = Numeric_new();
    tls->trade_bet.b_avail = Numeric_new();
    tls->trade_bet.q_avail = Numeric_new();
    tls->trade_bet.q_costs = Numeric_new();
    tls->trade_bet.q_ordered = Numeric_new();
    tls->trade_bet.q_fees = Numeric_new();
    tls->trade_bet.r0 = Numeric_new();
    tls->trades_load.trade = heap_malloc(sizeof(struct db_trade_rec));
    tls->trades_load.trade->b_cnanos = Numeric_new();
    tls->trades_load.trade->b_dnanos = Numeric_new();
    tls->trades_load.trade->b_price = Numeric_new();
    tls->trades_load.trade->b_b_ordered = Numeric_new();
    tls->trades_load.trade->b_b_filled = Numeric_new();
    tls->trades_load.trade->b_q_fees = Numeric_new();
    tls->trades_load.trade->b_q_filled = Numeric_new();
    tls->trades_load.trade->s_cnanos = Numeric_new();
    tls->trades_load.trade->s_dnanos = Numeric_new();
    tls->trades_load.trade->s_price = Numeric_new();
    tls->trades_load.trade->s_b_ordered = Numeric_new();
    tls->trades_load.trade->s_b_filled = Numeric_new();
    tls->trades_load.trade->s_q_fees = Numeric_new();
    tls->trades_load.trade->s_q_filled = Numeric_new();
    tls->trades_load.trade->q_return = Numeric_new();
    tls_set(abag_tls_key, tls);
  }
  return tls;
}

static void abag_tls_dtor(void *e) {
  struct abag_tls *restrict const tls = e;
  Numeric_delete(tls->candle_string.s);
  Numeric_delete(tls->position_state_load.p_state->sl_cnt);
  Numeric_delete(tls->position_state_load.p_state->sl_price);
  Numeric_delete(tls->position_state_load.p_state->sl_nanos);
  Numeric_delete(tls->position_state_load.p_state->sl_samples);
  Numeric_delete(tls->position_state_load.p_state->tl_cnt);
  Numeric_delete(tls->position_state_load.p_state->tl_price);
  Numeric_delete(tls->position_state_load.p_state->tl_nanos);
  Numeric_delete(tls->position_state_load.p_state->tl_samples);
  Numeric_delete(tls->position_state_load.p_state->tp_cnt);
  Numeric_delete(tls->position_state_load.p_state->tp_price);
  Numeric_delete(tls->position_state_load.p_state->tp_nanos);
  Numeric_delete(tls->position_state_load.p_state->tp_samples);
  heap_free(tls->position_state_load.p_state);
  Numeric_delete(tls->position_state_save.p_state->sl_cnt);
  Numeric_delete(tls->position_state_save.p_state->sl_price);
  Numeric_delete(tls->position_state_save.p_state->sl_nanos);
  Numeric_delete(tls->position_state_save.p_state->sl_samples);
  Numeric_delete(tls->position_state_save.p_state->tl_cnt);
  Numeric_delete(tls->position_state_save.p_state->tl_price);
  Numeric_delete(tls->position_state_save.p_state->tl_nanos);
  Numeric_delete(tls->position_state_save.p_state->tl_samples);
  Numeric_delete(tls->position_state_save.p_state->tp_cnt);
  Numeric_delete(tls->position_state_save.p_state->tp_price);
  Numeric_delete(tls->position_state_save.p_state->tp_nanos);
  Numeric_delete(tls->position_state_save.p_state->tp_samples);
  heap_free(tls->position_state_save.p_state);
  Numeric_delete(tls->trade_state_load.r0);
  Numeric_delete(tls->trade_state_load.t_state->fee_pc);
  Numeric_delete(tls->trade_state_load.t_state->tp_pc);
  Numeric_delete(tls->trade_state_load.t_state->pr_samples);
  heap_free(tls->trade_state_load.t_state);
  Numeric_delete(tls->trade_state_save.t_state->fee_pc);
  Numeric_delete(tls->trade_state_save.t_state->tp_pc);
  Numeric_delete(tls->trade_state_save.t_state->pr_samples);
  heap_free(tls->trade_state_save.t_state);
  Numeric_delete(tls->samples_per_nano.size);
  Numeric_delete(tls->samples_per_nano.duration);
  Numeric_delete(tls->samples_per_hour.rate);
  Numeric_delete(tls->samples_load.sample->nanos);
  Numeric_delete(tls->samples_load.sample->price);
  heap_free(tls->samples_load.sample);
  Numeric_delete(tls->samples_load.now);
  Numeric_delete(tls->samples_load.filter);
  Numeric_delete(tls->quote_return.r0);
  Numeric_delete(tls->position_pricing.r0);
  Numeric_delete(tls->position_pricing.r1);
  Numeric_delete(tls->position_pricing.r2);
  Numeric_delete(tls->position_pricing.r3);
  Numeric_delete(tls->position_open.csecs);
  Numeric_delete(tls->position_fill.csecs);
  Numeric_delete(tls->position_fill.dsecs);
  Numeric_delete(tls->position_fill.r0);
  Numeric_delete(tls->position_cancel.r0);
  Numeric_delete(tls->position_timeout.age);
  Numeric_delete(tls->position_timeout.stats_to);
  Numeric_delete(tls->position_timeout.factor_to);
  Numeric_delete(tls->position_timeout.total_to);
  Numeric_delete(tls->position_timeout.r0);
  Numeric_delete(tls->position_timeout.stats->open_min);
  Numeric_delete(tls->position_timeout.stats->open_max);
  Numeric_delete(tls->position_timeout.stats->open_avg);
  Numeric_delete(tls->position_timeout.stats->close_min);
  Numeric_delete(tls->position_timeout.stats->close_max);
  Numeric_delete(tls->position_timeout.stats->close_avg);
  Numeric_delete(tls->position_timeout.stats->candle_min);
  Numeric_delete(tls->position_timeout.stats->candle_max);
  Numeric_delete(tls->position_timeout.stats->candle_avg);
  heap_free(tls->position_timeout.stats);
  Numeric_delete(tls->position_maintain.m);
  Numeric_delete(tls->position_trigger.sr);
  Numeric_delete(tls->position_trade.o_pr);
  Numeric_delete(tls->position_trade.r0);
  Numeric_delete(tls->trade_maintain.q_delta);
  Numeric_delete(tls->trade_maintain.q_costs);
  Numeric_delete(tls->trade_maintain.q_profit);
  Numeric_delete(tls->trade_timeout.r0);
  Numeric_delete(tls->trade_pricing.ef_pc);
  Numeric_delete(tls->trade_pricing.r0);
  Numeric_delete(tls->trade_bet.hold->b);
  Numeric_delete(tls->trade_bet.hold->q);
  heap_free(tls->trade_bet.hold);
  Numeric_delete(tls->trade_bet.b_avail);
  Numeric_delete(tls->trade_bet.q_avail);
  Numeric_delete(tls->trade_bet.q_costs);
  Numeric_delete(tls->trade_bet.q_ordered);
  Numeric_delete(tls->trade_bet.q_fees);
  Numeric_delete(tls->trade_bet.r0);
  Numeric_delete(tls->trades_load.trade->b_cnanos);
  Numeric_delete(tls->trades_load.trade->b_dnanos);
  Numeric_delete(tls->trades_load.trade->b_price);
  Numeric_delete(tls->trades_load.trade->b_b_ordered);
  Numeric_delete(tls->trades_load.trade->b_b_filled);
  Numeric_delete(tls->trades_load.trade->b_q_fees);
  Numeric_delete(tls->trades_load.trade->b_q_filled);
  Numeric_delete(tls->trades_load.trade->s_cnanos);
  Numeric_delete(tls->trades_load.trade->s_dnanos);
  Numeric_delete(tls->trades_load.trade->s_price);
  Numeric_delete(tls->trades_load.trade->s_b_ordered);
  Numeric_delete(tls->trades_load.trade->s_b_filled);
  Numeric_delete(tls->trades_load.trade->s_q_fees);
  Numeric_delete(tls->trades_load.trade->s_q_filled);
  Numeric_delete(tls->trades_load.trade->q_return);
  heap_free(tls->trades_load.trade);
  heap_free(tls);
  tls_set(abag_tls_key, NULL);
}

void abagnale_init(void) { market_configs = Map_new(MarketConfigKeyMapOps, 0); }
void abagnale_destroy(void) { Map_delete(market_configs, NULL); }

static inline void trigger_init(struct Trigger *restrict const t) {
  t->cnt = 0;
  t->set = false;
  t->nanos = Numeric_copy(Numeric_0);
  t->price = Numeric_copy(Numeric_0);
}

static inline void trigger_reset(struct Trigger *restrict const tr) {
  tr->cnt = 0;
  tr->set = false;
  Numeric_copy_to(Numeric_0, tr->nanos);
  Numeric_copy_to(Numeric_0, tr->price);
}

static inline void trigger_delete(const struct Trigger *restrict const t) {
  Numeric_delete(t->nanos);
  Numeric_delete(t->price);
}

static inline void candle_init(struct Candle *restrict const c) {
  c->t = CANDLE_NONE;
  c->o = Numeric_copy(Numeric_0);
  c->c = Numeric_copy(Numeric_0);
  c->h = Numeric_copy(Numeric_0);
  c->l = Numeric_copy(Numeric_0);
  c->pc = Numeric_copy(Numeric_0);
  c->a = Numeric_copy(Numeric_0);
  c->onanos = Numeric_copy(Numeric_0);
  c->hnanos = Numeric_copy(Numeric_0);
  c->lnanos = Numeric_copy(Numeric_0);
  c->cnanos = Numeric_copy(Numeric_0);
}

struct Candle *Candle_new(void) {
  struct Candle *restrict const c = heap_malloc(sizeof(struct Candle));
  candle_init(c);
  return c;
}

void Candle_delete(void *restrict const c) {
  if (c == NULL)
    return;

  struct Candle *restrict const cd = c;
  Numeric_delete(cd->o);
  Numeric_delete(cd->c);
  Numeric_delete(cd->h);
  Numeric_delete(cd->l);
  Numeric_delete(cd->pc);
  Numeric_delete(cd->a);
  Numeric_delete(cd->onanos);
  Numeric_delete(cd->cnanos);
  Numeric_delete(cd->hnanos);
  Numeric_delete(cd->lnanos);
}

void Candle_reset(struct Candle *restrict const c) {
  c->t = CANDLE_NONE;
  Numeric_copy_to(Numeric_0, c->o);
  Numeric_copy_to(Numeric_0, c->h);
  Numeric_copy_to(Numeric_0, c->l);
  Numeric_copy_to(Numeric_0, c->c);
  Numeric_copy_to(Numeric_0, c->pc);
  Numeric_copy_to(Numeric_0, c->a);
  Numeric_copy_to(Numeric_0, c->onanos);
  Numeric_copy_to(Numeric_0, c->hnanos);
  Numeric_copy_to(Numeric_0, c->lnanos);
  Numeric_copy_to(Numeric_0, c->cnanos);
}

void Candle_copy_to(const struct Candle *restrict const src,
                    struct Candle *restrict const tgt) {
  tgt->t = src->t;
  Numeric_copy_to(src->o, tgt->o);
  Numeric_copy_to(src->c, tgt->c);
  Numeric_copy_to(src->h, tgt->h);
  Numeric_copy_to(src->l, tgt->l);
  Numeric_copy_to(src->pc, tgt->pc);
  Numeric_copy_to(src->a, tgt->a);
  Numeric_copy_to(src->onanos, tgt->onanos);
  Numeric_copy_to(src->cnanos, tgt->cnanos);
  Numeric_copy_to(src->hnanos, tgt->hnanos);
  Numeric_copy_to(src->lnanos, tgt->lnanos);
}

static char *candle_string(const struct Candle *restrict const c,
                           const char *restrict const c_id, const int c_sc) {
#define CANDLE_STRING_MAX_LENGTH (size_t)512
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const s = tls->candle_string.s;

  Numeric_sub_to(c->h, c->l, s);

  char *restrict const o = Numeric_to_char(c->o, c_sc);
  char *restrict const cl = Numeric_to_char(c->c, c_sc);
  char *restrict const h = Numeric_to_char(c->h, c_sc);
  char *restrict const l = Numeric_to_char(c->l, c_sc);
  char *restrict const s_info = Numeric_to_char(s, c_sc);
  char *restrict const pc = Numeric_to_char(c->pc, 4);
  char *restrict const a = Numeric_to_char(c->a, 4);
  char *restrict const open = nanos_to_iso8601(c->onanos);
  char *restrict const close = nanos_to_iso8601(c->cnanos);
  char *restrict const res = heap_malloc(CANDLE_STRING_MAX_LENGTH + 1);
  char i = ' ';

  switch (c->t) {
  case CANDLE_NONE:
    i = '?';
    break;
  case CANDLE_UP:
    i = '+';
    break;
  case CANDLE_DOWN:
    i = '-';
    break;
  }

  const int r = snprintf(
      res, CANDLE_STRING_MAX_LENGTH + 1,
      "[%c: O%s%s: H%s%s: L%s%s: C%s%s: S%s%s: %s%%: %srad: %s->%s]", i, o,
      c_id, h, c_id, l, c_id, cl, c_id, s_info, c_id, pc, a, open, close);

  if (r < 0 || (size_t)r >= CANDLE_STRING_MAX_LENGTH + 1)
    panic();

  Numeric_char_free(o);
  Numeric_char_free(h);
  Numeric_char_free(l);
  Numeric_char_free(cl);
  Numeric_char_free(s_info);
  Numeric_char_free(pc);
  Numeric_char_free(a);
  heap_free(open);
  heap_free(close);
  return res;
}

static inline void position_init(struct Position *restrict const p) {
  p->done = false;
  p->filled = false;
  p->id = NULL;
  p->cnanos = Numeric_copy(Numeric_0);
  p->dnanos = Numeric_copy(Numeric_0);
  p->pnanos = Numeric_copy(Numeric_0);
  p->price = Numeric_copy(Numeric_0);
  p->sl_price = Numeric_copy(Numeric_0);
  p->tp_price = Numeric_copy(Numeric_0);
  p->b_ordered = Numeric_copy(Numeric_0);
  p->b_filled = Numeric_copy(Numeric_0);
  p->q_fees = Numeric_copy(Numeric_0);
  p->q_filled = Numeric_copy(Numeric_0);
  p->cl_samples = Numeric_copy(Numeric_0);
  p->cl_factor = Numeric_copy(Numeric_e);
  p->sl_samples = Numeric_copy(Numeric_0);
  p->tl_samples = Numeric_copy(Numeric_0);
  p->tp_samples = Numeric_copy(Numeric_0);
  trigger_init(&p->sl_trg);
  trigger_init(&p->tl_trg);
  trigger_init(&p->tp_trg);
}

static inline void position_reset(struct Position *restrict const p) {
  p->done = false;
  p->filled = false;

  String_delete(p->id);
  p->id = NULL;

  Numeric_copy_to(Numeric_0, p->cnanos);
  Numeric_copy_to(Numeric_0, p->dnanos);
  Numeric_copy_to(Numeric_0, p->pnanos);
  Numeric_copy_to(Numeric_0, p->price);
  Numeric_copy_to(Numeric_0, p->sl_price);
  Numeric_copy_to(Numeric_0, p->tp_price);
  Numeric_copy_to(Numeric_0, p->b_ordered);
  Numeric_copy_to(Numeric_0, p->b_filled);
  Numeric_copy_to(Numeric_0, p->q_fees);
  Numeric_copy_to(Numeric_0, p->q_filled);
  Numeric_copy_to(Numeric_0, p->cl_samples);
  Numeric_copy_to(Numeric_0, p->sl_samples);
  Numeric_copy_to(Numeric_0, p->tl_samples);
  Numeric_copy_to(Numeric_0, p->tp_samples);
  trigger_reset(&p->sl_trg);
  trigger_reset(&p->tl_trg);
  trigger_reset(&p->tp_trg);
}

static inline void position_delete(const struct Position *restrict const p) {
  String_delete(p->id);
  Numeric_delete(p->cnanos);
  Numeric_delete(p->dnanos);
  Numeric_delete(p->pnanos);
  Numeric_delete(p->price);
  Numeric_delete(p->sl_price);
  Numeric_delete(p->tp_price);
  Numeric_delete(p->b_ordered);
  Numeric_delete(p->b_filled);
  Numeric_delete(p->q_fees);
  Numeric_delete(p->q_filled);
  Numeric_delete(p->cl_samples);
  Numeric_delete(p->cl_factor);
  Numeric_delete(p->sl_samples);
  Numeric_delete(p->tl_samples);
  Numeric_delete(p->tp_samples);
  trigger_delete(&p->sl_trg);
  trigger_delete(&p->tl_trg);
  trigger_delete(&p->tp_trg);
}

inline static const char *
position_type_string(const struct Position *restrict const p) {
  switch (p->type) {
  case POSITION_TYPE_LONG:
    return "Buy";
  case POSITION_TYPE_SHORT:
    return "Sell";
  default:
    panic();
  }
}

static char *position_string(const struct worker_ctx *restrict const w_ctx,
                             const struct Trade *restrict const t,
                             const struct Position *restrict const p) {
#define POSITION_STRING_MAX_LENGTH (size_t)512
  char *restrict const pr = Numeric_to_char(p->price, w_ctx->m->p_sc);
  char *restrict const sl_pr = Numeric_to_char(p->sl_price, w_ctx->m->p_sc);
  char *restrict const tp_pr = Numeric_to_char(p->tp_price, w_ctx->m->p_sc);
  char *restrict const b_o = Numeric_to_char(p->b_ordered, w_ctx->m->b_sc);
  char *restrict const q_fee = Numeric_to_char(p->q_fees, w_ctx->m->q_sc);
  char *restrict const q_f = Numeric_to_char(p->q_filled, w_ctx->m->q_sc);
  char *restrict const b_f = Numeric_to_char(p->b_filled, w_ctx->m->b_sc);
  char *restrict const c = nanos_to_iso8601(p->cnanos);
  char *restrict const d = nanos_to_iso8601(p->dnanos);
  char *restrict const res = heap_malloc(POSITION_STRING_MAX_LENGTH + 1);
  int r;

  if (p->id != NULL)
    r = snprintf(
        res, POSITION_STRING_MAX_LENGTH + 1,
        "Order: %s: %s %s%s@%s%s %s->%s, base: %s%s, quote: %s%s, fee: %s%s, "
        "stop-loss: %s%s@%s%s, take-profit: %s%s@%s%s",
        position_type_string(p), String_chars(p->id), b_o,
        String_chars(w_ctx->m->b_id), pr, String_chars(w_ctx->m->q_id), c, d,
        b_f, String_chars(w_ctx->m->b_id), q_f, String_chars(w_ctx->m->q_id),
        q_fee, String_chars(w_ctx->m->q_id), b_o, String_chars(w_ctx->m->b_id),
        sl_pr, String_chars(w_ctx->m->q_id), b_o, String_chars(w_ctx->m->b_id),
        tp_pr, String_chars(w_ctx->m->q_id));
  else
    r = snprintf(
        res, POSITION_STRING_MAX_LENGTH + 1,
        "Order: %s: %s%s@%s%s %s->%s, base: %s%s, quote: %s%s, fee: %s%s, "
        "stop-loss: %s%s@%s%s, take-profit: %s%s@%s%s",
        position_type_string(p), b_o, String_chars(w_ctx->m->b_id), pr,
        String_chars(w_ctx->m->q_id), c, d, b_f, String_chars(w_ctx->m->b_id),
        q_f, String_chars(w_ctx->m->q_id), q_fee, String_chars(w_ctx->m->q_id),
        b_o, String_chars(w_ctx->m->b_id), sl_pr, String_chars(w_ctx->m->q_id),
        b_o, String_chars(w_ctx->m->b_id), tp_pr, String_chars(w_ctx->m->q_id));

  if (r < 0 || (size_t)r >= POSITION_STRING_MAX_LENGTH + 1)
    panic();

  Numeric_char_free(pr);
  Numeric_char_free(sl_pr);
  Numeric_char_free(tp_pr);
  Numeric_char_free(b_o);
  Numeric_char_free(q_fee);
  Numeric_char_free(q_f);
  Numeric_char_free(b_f);
  heap_free(c);
  heap_free(d);
  return res;
}

static void position_state_load(const void *restrict const db,
                                const struct Trade *restrict const t,
                                struct Position *restrict const p) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct db_position_state_rec *restrict const p_state =
      tls->position_state_load.p_state;

  if (p->id != NULL &&
      db_position_state_restore(p_state, db, String_chars(proc_id),
                                String_chars(t->e_id), String_chars(t->m_id),
                                String_chars(p->id))) {

    Numeric_copy_to(p_state->sl_price, p->sl_trg.price);
    Numeric_copy_to(p_state->sl_nanos, p->sl_trg.nanos);
    Numeric_copy_to(p_state->sl_samples, p->sl_samples);
    // XXX: long -> uintmax_t
    p->sl_trg.cnt = Numeric_to_long(p_state->sl_cnt);
    p->sl_trg.set = p_state->sl;

    Numeric_copy_to(p_state->tl_price, p->tl_trg.price);
    Numeric_copy_to(p_state->tl_nanos, p->tl_trg.nanos);
    Numeric_copy_to(p_state->tl_samples, p->tl_samples);
    // XXX: long -> uintmax_t
    p->tl_trg.cnt = Numeric_to_long(p_state->tl_cnt);
    p->tl_trg.set = p_state->tl;

    Numeric_copy_to(p_state->tp_price, p->tp_trg.price);
    Numeric_copy_to(p_state->tp_nanos, p->tp_trg.nanos);
    Numeric_copy_to(p_state->tp_samples, p->tp_samples);
    // XXX: long -> uintmax_t
    p->tp_trg.cnt = Numeric_to_long(p_state->tp_cnt);
    p->tp_trg.set = p_state->tp;
  }
}

static void position_state_save(const void *restrict const db,
                                const struct Trade *restrict const t,
                                const struct Position *restrict const p) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct db_position_state_rec *restrict const p_state =
      tls->position_state_save.p_state;

  if (p->id != NULL) {
    // XXX: uintmax_t -> long
    Numeric_from_long_to(p->sl_trg.cnt, p_state->sl_cnt);
    Numeric_copy_to(p->sl_trg.price, p_state->sl_price);
    Numeric_copy_to(p->sl_trg.nanos, p_state->sl_nanos);
    Numeric_copy_to(p->sl_samples, p_state->sl_samples);
    p_state->sl = p->sl_trg.set;

    // XXX: uintmax_t -> long
    Numeric_from_long_to(p->tl_trg.cnt, p_state->tl_cnt);
    Numeric_copy_to(p->tl_trg.price, p_state->tl_price);
    Numeric_copy_to(p->tl_trg.nanos, p_state->tl_nanos);
    Numeric_copy_to(p->tl_samples, p_state->tl_samples);
    p_state->tl = p->tl_trg.set;

    // XXX: uintmax_t -> long
    Numeric_from_long_to(p->tp_trg.cnt, p_state->tp_cnt);
    Numeric_copy_to(p->tp_trg.price, p_state->tp_price);
    Numeric_copy_to(p->tp_trg.nanos, p_state->tp_nanos);
    Numeric_copy_to(p->tp_samples, p_state->tp_samples);
    p_state->tp = p->tp_trg.set;

    db_position_state_persist(db, String_chars(proc_id), String_chars(t->e_id),
                              String_chars(t->m_id), String_chars(p->id),
                              p_state);
  }
}

static void trade_state_load(const void *restrict const db,
                             struct Trade *restrict const t) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const r0 = tls->trade_state_load.r0;
  struct db_trade_state_rec *restrict const t_state =
      tls->trade_state_load.t_state;

  if (t->id != NULL &&
      db_trade_state_restore(t_state, db, String_chars(proc_id),
                             String_chars(t->id))) {

    Numeric_copy_to(t_state->fee_pc, t->fee_pc);
    Numeric_copy_to(t_state->tp_pc, t->tp_pc);
    Numeric_copy_to(t_state->pr_samples, t->pr_samples);

    Numeric_div_to(t->fee_pc, Numeric_100, r0);
    Numeric_add_to(r0, Numeric_1, t->fee_pf);
    Numeric_div_to(t->tp_pc, Numeric_100, r0);
    Numeric_add_to(r0, Numeric_1, t->tp_pf);
  }

  position_state_load(db, t, &t->p_long);
  position_state_load(db, t, &t->p_short);
}

static void trade_state_save(const void *restrict const db,
                             const struct Trade *restrict const t) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct db_trade_state_rec *restrict const t_state =
      tls->trade_state_save.t_state;

  if (t->id != NULL) {
    Numeric_copy_to(t->fee_pc, t_state->fee_pc);
    Numeric_copy_to(TRADE_IS_READY(t) ? t->tp_pc : Numeric_0, t_state->tp_pc);
    Numeric_copy_to(t->pr_samples, t_state->pr_samples);

    db_trade_state_persist(db, String_chars(proc_id), String_chars(t->id),
                           t_state);
  }

  position_state_save(db, t, &t->p_long);
  position_state_save(db, t, &t->p_short);
}

static inline struct Trade *trade_new(struct String *restrict const e_id,
                                      struct String *restrict const m_id) {
  struct Trade *restrict const t = heap_calloc(1, sizeof(struct Trade));
  t->id = NULL;
  t->e_id = String_copy(e_id);
  t->m_id = String_copy(m_id);
  t->status = TRADE_STATUS_NEW;
  t->fee_pc = Numeric_copy(Numeric_0);
  t->fee_pf = Numeric_copy(Numeric_1);
  t->tp_pc = Numeric_copy(Numeric_0);
  t->tp_pf = Numeric_copy(Numeric_1);
  t->q_return = Numeric_copy(Numeric_0);
  t->pr_samples = Numeric_copy(Numeric_0);
  t->a = NULL;
  mutex_init(&t->mtx);
  candle_init(&t->open_cd);
  trigger_init(&t->open_trg);
  position_init(&t->p_long);
  t->p_long.type = POSITION_TYPE_LONG;
  position_init(&t->p_short);
  t->p_short.type = POSITION_TYPE_SHORT;
  return t;
}

static inline void trade_delete(void *restrict const t) {
  if (t == NULL)
    return;

  struct Trade *restrict const trade = t;
  String_delete(trade->id);
  String_delete(trade->e_id);
  String_delete(trade->m_id);
  Numeric_delete(trade->fee_pc);
  Numeric_delete(trade->fee_pf);
  Numeric_delete(trade->tp_pc);
  Numeric_delete(trade->tp_pf);
  Numeric_delete(trade->q_return);
  Numeric_delete(trade->pr_samples);
  Candle_delete(&trade->open_cd);
  trigger_delete(&trade->open_trg);
  position_delete(&trade->p_long);
  position_delete(&trade->p_short);
  mutex_destroy(&trade->mtx);
  heap_free(trade);
}

inline static void
samples_per_nano(struct Numeric *restrict const ret,
                 const struct Array *restrict const samples) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const size = tls->samples_per_nano.size;
  struct Numeric *restrict const duration = tls->samples_per_nano.duration;
  const size_t s_size = Array_size(samples);

  if (s_size > 1) {
    const struct Sample *restrict const s_tail = Array_tail(samples);
    const struct Sample *restrict const s_head = Array_head(samples);

    Numeric_from_long_to(s_size, size);
    Numeric_sub_to(s_tail->nanos, s_head->nanos, duration);

    if (Numeric_cmp(Numeric_0, duration) != 0)
      Numeric_div_to(size, duration, ret);
    else
      Numeric_copy_to(Numeric_0, ret);

  } else
    Numeric_copy_to(Numeric_0, ret);
}

inline static void
samples_per_hour(struct Numeric *restrict const ret,
                 const struct Array *restrict const samples) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const rate = tls->samples_per_hour.rate;

  samples_per_nano(rate, samples);
  Numeric_mul_to(rate, Numeric_hour_ns, ret);
}

static void samples_load(struct Array *restrict const a,
                         const struct worker_ctx *restrict const w_ctx) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const now = tls->samples_load.now;
  struct Numeric *restrict const filter = tls->samples_load.filter;
  struct db_sample_rec *restrict const sample = tls->samples_load.sample;

  if (w_ctx->m_cnf == NULL || w_ctx->m_cnf->wnanos == NULL)
    return;

  nanos_now(now);
  Numeric_sub_to(now, w_ctx->m_cnf->wnanos, filter);

  db_samples_open(w_ctx->db, String_chars(w_ctx->e->id),
                  String_chars(w_ctx->m->id), filter);

  while (!terminated && db_samples_next(sample, w_ctx->db)) {
    struct Sample *restrict const s = Sample_new();
    s->m_id = String_copy(w_ctx->m->id);
    s->nanos = Numeric_copy(sample->nanos);
    s->price = Numeric_copy(sample->price);

    Array_add_tail(a, s);
  }

  db_samples_close(w_ctx->db);

  if (verbose && !terminated && Array_size(a) > 1) {
    const struct Sample *restrict const s_head = Array_head(a);
    const struct Sample *restrict const s_tail = Array_tail(a);
    char *restrict const b = nanos_to_iso8601(s_head->nanos);
    char *restrict const e = nanos_to_iso8601(s_tail->nanos);

    wout("%s: %s: Tickers: %s->%s (%zu)\n", String_chars(w_ctx->e->nm),
         String_chars(w_ctx->m->nm), b, e, Array_size(a));

    heap_free(b);
    heap_free(e);
  }
}

static bool quote_return(struct Numeric *restrict const q_return,
                         const struct worker_ctx *restrict const w_ctx) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const r0 = tls->quote_return.r0;
  void *const *restrict items;

  if (w_ctx->m_cnf == NULL)
    return false;

  if (!String_equals(w_ctx->m->q_id, w_ctx->m_cnf->r_id)) {
    struct Market *restrict q_m = NULL;
    struct Market *restrict b_m = NULL;
    struct Array *restrict const markets = w_ctx->e->markets();

    items = Array_items(markets);
    for (size_t i = Array_size(markets); i-- > 0;) {
      struct Market *restrict const needle = items[i];

      if (String_equals(needle->q_id, w_ctx->m_cnf->r_id) &&
          String_equals(needle->b_id, w_ctx->m->q_id))
        q_m = needle;

      if (String_equals(needle->b_id, w_ctx->m_cnf->r_id) &&
          String_equals(needle->q_id, w_ctx->m->q_id))
        b_m = needle;
    }

    struct String *restrict q_m_id = q_m != NULL ? String_copy(q_m->id) : NULL;
    struct String *restrict b_m_id = b_m != NULL ? String_copy(b_m->id) : NULL;
    q_m = NULL;
    b_m = NULL;
    Array_unlock(markets);

    if (q_m_id == NULL && b_m_id == NULL) {
      werr("%s: %s: Markets: Not available: %s@%s %s@%s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(w_ctx->m->q_id), String_chars(w_ctx->m_cnf->r_id),
           String_chars(w_ctx->m_cnf->r_id), String_chars(w_ctx->m->q_id));

      return false;
    }

    struct Array *restrict q_samples = NULL;
    struct Array *restrict b_samples = NULL;

    Map_lock(market_samples);

    if (q_m_id != NULL)
      q_samples = Map_get(market_samples, q_m_id);

    if (b_m_id != NULL)
      b_samples = Map_get(market_samples, b_m_id);

    Map_unlock(market_samples);

    String_delete(q_m_id);
    String_delete(b_m_id);
    q_m_id = NULL;
    b_m_id = NULL;

    if (q_samples == NULL && b_samples == NULL) {
      werr("%s: %s: Tickers: Not available: %s@%s %s@%s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(w_ctx->m->q_id), String_chars(w_ctx->m_cnf->r_id),
           String_chars(w_ctx->m_cnf->r_id), String_chars(w_ctx->m->q_id));

      return false;
    }

    const struct Sample *restrict q_sample = NULL;
    const struct Sample *restrict b_sample = NULL;

    if (q_samples != NULL) {
      Array_lock(q_samples);
      q_sample = Array_tail(q_samples);

      if (q_sample != NULL) {
        Numeric_div_to(Numeric_1, q_sample->price, r0);
        Numeric_mul_to(r0, w_ctx->m_cnf->r_amount, q_return);
        Numeric_scale(q_return, w_ctx->m->q_sc);
      }

      Array_unlock(q_samples);
    }

    if (b_samples != NULL) {
      Array_lock(b_samples);
      b_sample = Array_tail(b_samples);

      if (b_sample != NULL) {
        Numeric_mul_to(w_ctx->m_cnf->r_amount, b_sample->price, q_return);
        Numeric_scale(q_return, w_ctx->m->q_sc);
      }

      Array_unlock(b_samples);
    }

    if (q_sample == NULL && b_sample == NULL) {
      werr("%s: %s: Tickers: Not available: %s@%s %s@%s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(w_ctx->m->q_id), String_chars(w_ctx->m_cnf->r_id),
           String_chars(w_ctx->m_cnf->r_id), String_chars(w_ctx->m->q_id));

      return false;
    }
  } else
    Numeric_copy_to(w_ctx->m_cnf->r_amount, q_return);

  if (Numeric_cmp(q_return, w_ctx->m->q_inc) < 0)
    Numeric_copy_to(w_ctx->m->q_inc, q_return);

  return true;
}

static void position_pricing(const struct worker_ctx *restrict const w_ctx,
                             struct Trade *restrict const t,
                             struct Position *restrict const p,
                             const bool create) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const r0 = tls->position_pricing.r0;
  struct Numeric *restrict const r1 = tls->position_pricing.r1;
  struct Numeric *restrict const r2 = tls->position_pricing.r2;
  struct Numeric *restrict const r3 = tls->position_pricing.r2;

  /*
   * Let
   *  b = Base amount
   *  p = Order price
   *  fpc = Fee percent (e.g. 0.2% = 0.002)
   *  fee = Fee percent factor (e.g. 0.2% = 1.002; fpc + 1)
   *  tgt = Volatility percent factor (e.g. 0.2% = 1.002)
   *  tp = Targetted quote return
   *  tp_pr_long = Take profit price for a long position
   *  sl_pr_long = Stop loss price for a long position
   *  tp_pr_short = Take profit price for a short position
   *  sl_pr_short = Stop loss price for a short position
   *
   *
   * I. b * p * tgt * fee - b * p * fee = tp
   *
   * => (p * fee)(b * tgt - b) = tp
   *
   * => p * fee * b * (tgt - 1) = tp
   *
   *                 tp
   * => b = ---------------------
   *         p * fee * (tgt - 1)
   *
   *
   * II. b * sl_pr_long * fee - b * p * fee = b * sl_pr_long * fpc + b * p * fpc
   *
   * => b * fee * (sl_pr_long - p) = b * fpc * (sl_pr_long + p)
   *
   * => fee * sl_pr_long - fee * p = fpc * sl_pr_long + fpc * p
   *
   * => fee * sl_pr_long - fpc * sl_pr_long = fpc * p + fee * p
   *
   * => sl_pr_long * (fee - fpc) = p * (fpc + fee)
   *
   *                  p * (fpc + fee)
   * => sl_pr_long = -----------------
   *                     fee - fpc
   *
   * Let
   *  fpc = fee - 1
   *
   * => sl_pr_long = p * (2 * fee - 1)
   *
   *
   * III. b * tp_pr_long * fee - b * p * fee
   *      = tp + b * tp_pr_long * fpc + b * p * fpc
   *
   * => b * tp_pr_long * fee - b * tp_pr_long * fpc
   *    = tp + b * p * fee + b * p * fpc
   *
   * => b * tp_pr_long * (fee - fpc) = tp + b * p * (fee + fpc)
   *
   *                  tp + b * p * (fee + fpc)
   * => tp_pr_long = --------------------------
   *                     b * (fee - fpc)
   *
   * Let
   *  fpc = fee - 1
   *
   *                  tp + b * p * (2 * fee - 1)
   * => tp_pr_long = ------------------------------
   *                             b
   *
   *                  tp
   * => tp_pr_long = ---- + sl_pr_long
   *                  b
   *
   *
   * IV. b * p * fee - b * sl_pr_short * fee
   *     = b * sl_pr_short * fpc + b * p * fpc
   *
   * => b * fee * (p - sl_pr_short) = b * fpc * (sl_pr_short + p)
   *
   * => fee * p - fee * sl_pr_short = fpc * sl_pr_short + fpc * p
   *
   * => fee * p - fpc * p = fpc * sl_pr_short + fee * sl_pr_short
   *
   * => p * (fee - fpc) = sl_pr_short * (fpc + fee)
   *
   *                   p * (fee - fpc)
   * => sl_pr_short = -----------------
   *                      fpc + fee
   *
   * Let
   *   fpc = fee - 1
   *
   *                        p
   * => sl_pr_short = -------------
   *                   2 * fee - 1
   *
   *
   * V. b * p * fee - b * tp_pr_short * fee
   *    = tp + b * p * fpc + b * tp_pr_short * fpc
   *
   * => b * p * fee - tp - b * p * fpc
   *    = b * tp_pr_short * fpc + b * tp_pr_short * fee
   *
   *
   * => b * p * (fee - fpc) - tp = tp_pr_short * b * (fpc + fee)
   *
   *                   b * p * (fee - fpc) - tp
   * => tp_pr_short = --------------------------
   *                       b * (fpc + fee)
   *
   * Let
   *   fpc = fee - 1
   *
   *                      b * p - tp
   * => tp_pr_short = -------------------
   *                   b * (2 * fee - 1)
   *
   *                        p                  tp
   * => tp_pr_short = ------------- - -------------------
   *                   2 * fee - 1     b * (2 * fee - 1)
   *
   *                                        tp
   *                = sl_pr_short - -------------------
   *                                 b * (2 * fee - 1)
   */

  if (create) {
    Numeric_sub_to(t->tp_pf, Numeric_1, r0);
    // r0 = tgt - 1
    Numeric_mul_to(p->price, t->fee_pf, r1);
    // r1 = p * fee
    Numeric_mul_to(r0, r1, r2);
    // r2 = p * fee * (tgt - 1)
    Numeric_div_to(t->q_return, r2, p->b_ordered);
    Numeric_scale(p->b_ordered, w_ctx->m->b_sc);

    if (Numeric_cmp(p->b_ordered, w_ctx->m->b_inc) < 0)
      Numeric_copy_to(w_ctx->m->b_inc, p->b_ordered);

    // Apply exchange limits
    char *restrict b_min = NULL;
    char *restrict b_max = NULL;
    char *restrict q_min = NULL;
    char *restrict q_max = NULL;

    if (w_ctx->m->b_min_opt != NULL &&
        Numeric_cmp(p->b_ordered, w_ctx->m->b_min_opt) < 0) {
      Numeric_copy_to(w_ctx->m->b_min_opt, p->b_ordered);
      if (verbose)
        b_min = Numeric_to_char(w_ctx->m->b_min_opt, w_ctx->m->b_sc);
    }

    if (w_ctx->m->b_max_opt != NULL &&
        Numeric_cmp(p->b_ordered, w_ctx->m->b_max_opt) > 0) {
      Numeric_copy_to(w_ctx->m->b_max_opt, p->b_ordered);
      if (verbose)
        b_max = Numeric_to_char(w_ctx->m->b_max_opt, w_ctx->m->b_sc);
    }

    Numeric_mul_to(p->b_ordered, p->price, r0);
    Numeric_scale(r0, w_ctx->m->q_sc);

    if (w_ctx->m->q_min_opt != NULL &&
        Numeric_cmp(r0, w_ctx->m->q_min_opt) < 0) {
      Numeric_div_to(w_ctx->m->q_min_opt, p->price, p->b_ordered);
      Numeric_mul_to(p->b_ordered, p->price, r0);
      Numeric_scale(r0, w_ctx->m->q_sc);
      if (verbose)
        q_min = Numeric_to_char(w_ctx->m->q_min_opt, w_ctx->m->q_sc);
    }

    if (w_ctx->m->q_max_opt != NULL &&
        Numeric_cmp(r0, w_ctx->m->q_max_opt) > 0) {
      Numeric_div_to(w_ctx->m->q_max_opt, p->price, p->b_ordered);
      Numeric_mul_to(p->b_ordered, p->price, r0);
      Numeric_scale(r0, w_ctx->m->q_sc);
      if (verbose)
        q_max = Numeric_to_char(w_ctx->m->q_max_opt, w_ctx->m->q_sc);
    }

    Numeric_scale(p->b_ordered, w_ctx->m->b_sc);

    if (b_min != NULL || b_max != NULL || q_min != NULL || q_max != NULL) {
      wout("%s: %s: Limits:", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm));

      if (b_min != NULL) {
        wout(" base>=%s%s", b_min, String_chars(w_ctx->m->b_id));
        Numeric_char_free(b_min);
      }

      if (b_max != NULL) {
        wout(" base<=%s%s", b_max, String_chars(w_ctx->m->b_id));
        Numeric_char_free(b_max);
      }

      if (q_min != NULL) {
        wout(" quote>=%s%s", q_min, String_chars(w_ctx->m->q_id));
        Numeric_char_free(q_min);
      }

      if (q_max != NULL) {
        wout(" quote<=%s%s", q_max, String_chars(w_ctx->m->q_id));
        Numeric_char_free(q_max);
      }

      wout("\n");
    }
  }

  Numeric_mul_to(t->fee_pf, Numeric_2, r1);
  // r1 = 2 * fee
  Numeric_sub_to(r1, Numeric_1, r0);
  // r0 = 2 * fee - 1
  Numeric_div_to(t->q_return, p->b_ordered, r1);
  // r1 = tp / b
  Numeric_mul_to(p->b_ordered, r0, r2);
  // r2 = b * (2 * fee - 1)
  Numeric_div_to(t->q_return, r2, r3);
  // r3 = tp / (b * (2 * fee - 1))

  switch (p->type) {
  case POSITION_TYPE_LONG:
    Numeric_mul_to(p->price, r0, p->sl_price);
    Numeric_add_to(p->sl_price, r1, p->tp_price);
    Numeric_scale(p->sl_price, w_ctx->m->p_sc);
    Numeric_scale(p->tp_price, w_ctx->m->p_sc);

    Numeric_sub_to(p->sl_price, p->price, r0);
    if (Numeric_cmp(r0, w_ctx->m->p_inc) < 0) {
      Numeric_add_to(p->sl_price, w_ctx->m->p_inc, r0);
      Numeric_copy_to(r0, p->sl_price);
      Numeric_scale(p->sl_price, w_ctx->m->p_sc);
    }

    Numeric_sub_to(p->tp_price, p->sl_price, r0);
    if (Numeric_cmp(r0, w_ctx->m->p_inc) <= 0) {
      Numeric_add_to(p->tp_price, w_ctx->m->p_inc, r0);
      Numeric_copy_to(r0, p->tp_price);
      Numeric_scale(p->tp_price, w_ctx->m->p_sc);
    }
    break;
  case POSITION_TYPE_SHORT:
    Numeric_div_to(p->price, r0, p->sl_price);
    Numeric_sub_to(p->sl_price, r3, p->tp_price);
    Numeric_scale(p->sl_price, w_ctx->m->p_sc);
    Numeric_scale(p->tp_price, w_ctx->m->p_sc);

    Numeric_sub_to(p->price, p->sl_price, r0);
    if (Numeric_cmp(r0, w_ctx->m->p_inc) < 0) {
      Numeric_sub_to(p->sl_price, w_ctx->m->p_inc, r0);
      Numeric_copy_to(r0, p->sl_price);
      Numeric_scale(p->sl_price, w_ctx->m->p_sc);
    }

    Numeric_sub_to(p->sl_price, p->tp_price, r0);
    if (Numeric_cmp(r0, w_ctx->m->p_inc) <= 0) {
      Numeric_sub_to(p->tp_price, w_ctx->m->p_inc, r0);
      Numeric_copy_to(r0, p->tp_price);
      Numeric_scale(p->tp_price, w_ctx->m->p_sc);
    }
    break;
  default:
    panic();
  }

  // Ensure prices are multiples of the price increment
  Numeric_div_to(p->sl_price, w_ctx->m->p_inc, r0);
  Numeric_scale(r0, 0);
  if (Numeric_cmp(r0, Numeric_0) == 0)
    Numeric_copy_to(Numeric_1, r0);
  Numeric_mul_to(r0, w_ctx->m->p_inc, p->sl_price);
  Numeric_scale(p->sl_price, w_ctx->m->p_sc);

  Numeric_div_to(p->tp_price, w_ctx->m->p_inc, r0);
  Numeric_scale(r0, 0);
  if (Numeric_cmp(r0, Numeric_0) == 0)
    Numeric_copy_to(Numeric_1, r0);
  Numeric_mul_to(r0, w_ctx->m->p_inc, p->tp_price);
  Numeric_scale(p->tp_price, w_ctx->m->p_sc);

  // Apply exchange limits
  if (create && (w_ctx->m->q_min_opt != NULL || w_ctx->m->q_max_opt != NULL)) {
    switch (p->type) {
    case POSITION_TYPE_LONG:
      if (w_ctx->m->q_max_opt != NULL) {
        Numeric_mul_to(p->sl_price, p->b_ordered, r0);
        if (Numeric_cmp(r0, w_ctx->m->q_max_opt) > 0) {
          /*
           * sl_pr_long * b <= q_max_opt
           * => b <= q_max_opt / sl_pr_long
           */
          Numeric_div_to(w_ctx->m->q_max_opt, p->sl_price, p->b_ordered);
          Numeric_scale(p->b_ordered, w_ctx->m->b_sc);
        }
        Numeric_mul_to(p->tp_price, p->b_ordered, r0);
        if (Numeric_cmp(r0, w_ctx->m->q_max_opt) > 0) {
          /*
           * tp_pr_long * b <= q_max_opt
           * => b <= q_max_opt / tp_pr_long
           */
          Numeric_div_to(w_ctx->m->q_max_opt, p->tp_price, p->b_ordered);
          Numeric_scale(p->b_ordered, w_ctx->m->b_sc);
        }
      }
      break;
    case POSITION_TYPE_SHORT:
      if (w_ctx->m->q_min_opt != NULL) {
        Numeric_mul_to(p->sl_price, p->b_ordered, r0);
        if (Numeric_cmp(r0, w_ctx->m->q_min_opt) < 0) {
          /*
           * sl_pr_short * b >= q_min_opt
           * => b >= q_min_opt / sl_pr_short
           */
          Numeric_div_to(w_ctx->m->q_min_opt, p->sl_price, p->b_ordered);
          Numeric_scale(p->b_ordered, w_ctx->m->b_sc);
        }
        Numeric_mul_to(p->tp_price, p->b_ordered, r0);
        if (Numeric_cmp(r0, w_ctx->m->q_min_opt) < 0) {
          /*
           * tp_pr_short * b >= q_min_opt
           * => b >= q_min_opt / tp_pr_long
           */
          Numeric_div_to(w_ctx->m->q_min_opt, p->tp_price, p->b_ordered);
          Numeric_scale(p->b_ordered, w_ctx->m->b_sc);
        }
      }
      break;
    default:
      panic();
    }
  }
}

static void position_create(const struct worker_ctx *restrict const w_ctx,
                            struct Trade *restrict const t,
                            struct Position *restrict const p) {
  char t_id[DATABASE_UUID_MAX_LENGTH + 1] = {0};

  switch (p->type) {
  case POSITION_TYPE_LONG:
    if (t->id == NULL) {
      db_trade_bcreate(t_id, w_ctx->db, String_chars(w_ctx->e->id),
                       String_chars(w_ctx->m->id), String_chars(w_ctx->m->b_id),
                       String_chars(w_ctx->m->q_id), String_chars(p->id),
                       t->q_return, p->b_ordered, p->price);
      t->id = String_cnew(t_id);
    } else
      db_trade_bupdate(w_ctx->db, String_chars(t->id), String_chars(p->id),
                       p->b_ordered, p->price);

    t->status = TRADE_STATUS_BUYING;
    break;
  case POSITION_TYPE_SHORT:
    if (t->id == NULL) {
      db_trade_screate(t_id, w_ctx->db, String_chars(w_ctx->e->id),
                       String_chars(w_ctx->m->id), String_chars(w_ctx->m->b_id),
                       String_chars(w_ctx->m->q_id), String_chars(p->id),
                       t->q_return, p->b_ordered, p->price);
      t->id = String_cnew(t_id);
    } else
      db_trade_supdate(w_ctx->db, String_chars(t->id), String_chars(p->id),
                       p->b_ordered, p->price);

    t->status = TRADE_STATUS_SELLING;
    break;
  default:
    panic();
  }

  p->done = false;
  p->filled = false;
  position_pricing(w_ctx, t, p, false);
  nanos_now(p->cnanos);
}

static void position_open(const struct worker_ctx *restrict const w_ctx,
                          struct Trade *restrict const t,
                          struct Position *restrict const p,
                          const struct Order *restrict const order) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const csecs = tls->position_open.csecs;

  Numeric_copy_to(order->cnanos, p->cnanos);
  Numeric_copy_to(order->b_filled, p->b_filled);
  Numeric_copy_to(order->q_filled, p->q_filled);
  Numeric_copy_to(order->q_fees, p->q_fees);
  p->filled = Numeric_cmp(Numeric_0, order->b_filled) != 0;

  Numeric_div_to(p->cnanos, Numeric_sec_ns, csecs);

  switch (p->type) {
  case POSITION_TYPE_LONG:
    db_trade_bopen(w_ctx->db, String_chars(w_ctx->e->id),
                   String_chars(w_ctx->m->id), String_chars(order->id), csecs,
                   order->b_filled, order->q_filled, order->q_fees);
    break;
  case POSITION_TYPE_SHORT:
    db_trade_sopen(w_ctx->db, String_chars(w_ctx->e->id),
                   String_chars(w_ctx->m->id), String_chars(order->id), csecs,
                   order->b_filled, order->q_filled, order->q_fees);
    break;
  default:
    panic();
  }
}

static void position_fill(const struct worker_ctx *restrict const w_ctx,
                          struct Trade *restrict const t,
                          struct Position *restrict const p,
                          const struct Order *restrict const order) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const csecs = tls->position_fill.csecs;
  struct Numeric *restrict const dsecs = tls->position_fill.dsecs;
  struct Numeric *restrict const r0 = tls->position_fill.r0;

  Numeric_copy_to(order->cnanos, p->cnanos);
  Numeric_copy_to(order->b_filled, p->b_filled);
  Numeric_copy_to(order->q_filled, p->q_filled);
  Numeric_copy_to(order->q_fees, p->q_fees);
  p->filled = Numeric_cmp(Numeric_0, order->b_filled) != 0;

  if (order->settled) {
    p->done = true;
    Numeric_copy_to(order->dnanos, p->dnanos);
    Numeric_copy_to(Numeric_e, p->cl_factor);
    trigger_reset(&p->sl_trg);
    trigger_reset(&p->tl_trg);
    trigger_reset(&p->tp_trg);
  }

  const bool t_done = t->p_long.done && t->p_short.done;

  Numeric_div_to(p->cnanos, Numeric_sec_ns, csecs);
  Numeric_div_to(p->dnanos, Numeric_sec_ns, dsecs);

  switch (p->type) {
  case POSITION_TYPE_LONG:
    db_trade_bfill(w_ctx->db, String_chars(w_ctx->e->id),
                   String_chars(w_ctx->m->id), String_chars(order->id), csecs,
                   order->settled ? dsecs : NULL, order->b_filled,
                   order->q_filled, order->q_fees, t_done);

    if (t_done)
      t->status = TRADE_STATUS_DONE;
    else if (order->settled)
      t->status = TRADE_STATUS_BOUGHT;

    if (t->status == TRADE_STATUS_DONE || t->status == TRADE_STATUS_BOUGHT) {
      Numeric_sub_to(p->dnanos, p->cnanos, r0);

      if (t->p_short.id == NULL)
        db_stats_open_duration(w_ctx->db, String_chars(w_ctx->e->id),
                               String_chars(w_ctx->m->id), r0);
      else
        db_stats_close_duration(w_ctx->db, String_chars(w_ctx->e->id),
                                String_chars(w_ctx->m->id), r0);
    }
    break;
  case POSITION_TYPE_SHORT:
    db_trade_sfill(w_ctx->db, String_chars(w_ctx->e->id),
                   String_chars(w_ctx->m->id), String_chars(order->id), csecs,
                   order->settled ? dsecs : NULL, order->b_filled,
                   order->q_filled, order->q_fees, t_done);

    if (t_done)
      t->status = TRADE_STATUS_DONE;
    else if (order->settled)
      t->status = TRADE_STATUS_SOLD;

    if (t->status == TRADE_STATUS_DONE || t->status == TRADE_STATUS_SOLD) {
      Numeric_sub_to(p->dnanos, p->cnanos, r0);

      if (t->p_long.id == NULL)
        db_stats_open_duration(w_ctx->db, String_chars(w_ctx->e->id),
                               String_chars(w_ctx->m->id), r0);
      else
        db_stats_close_duration(w_ctx->db, String_chars(w_ctx->e->id),
                                String_chars(w_ctx->m->id), r0);
    }
    break;
  default:
    panic();
  }
}

static void position_cancel(const struct worker_ctx *restrict const w_ctx,
                            struct Trade *restrict const t,
                            struct Position *restrict const p) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const r0 = tls->position_cancel.r0;

  Numeric_mul_to(p->cl_factor, Numeric_e, r0);
  Numeric_copy_to(r0, p->cl_factor);

  switch (p->type) {
  case POSITION_TYPE_LONG:
    if (t->p_short.id != NULL) {
      db_trade_breset(w_ctx->db, String_chars(w_ctx->e->id),
                      String_chars(w_ctx->m->id), String_chars(p->id));

      t->status = TRADE_STATUS_SOLD;
    }
    break;
  case POSITION_TYPE_SHORT:
    if (t->p_long.id != NULL) {
      db_trade_sreset(w_ctx->db, String_chars(w_ctx->e->id),
                      String_chars(w_ctx->m->id), String_chars(p->id));

      t->status = TRADE_STATUS_BOUGHT;
    }
    break;
  default:
    panic();
  }

  position_reset(p);

  if (t->p_long.id == NULL && t->p_short.id == NULL) {
    db_trade_delete(w_ctx->db, String_chars(t->id));

    if (verbose)
      wout("%s: %s: Position: Cancelled: %s\n", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm), String_chars(t->id));

    String_delete(t->id);
    t->id = NULL;
    t->status = TRADE_STATUS_CANCELLED;
  }
}

static void position_timeout(const struct worker_ctx *restrict const w_ctx,
                             struct Trade *restrict t,
                             struct Position *restrict p,
                             const struct Array *restrict const samples,
                             const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const age = tls->position_timeout.age;
  struct Numeric *restrict const stats_to = tls->position_timeout.stats_to;
  struct Numeric *restrict const factor_to = tls->position_timeout.factor_to;
  struct Numeric *restrict const total_to = tls->position_timeout.total_to;
  struct Numeric *restrict const r0 = tls->position_timeout.r0;
  struct db_stats_rec *restrict const stats = tls->position_timeout.stats;
  const struct Numeric *restrict min_nanos = NULL;
  const struct Numeric *restrict max_nanos = NULL;
  const bool db = db_stats(stats, w_ctx->db, String_chars(w_ctx->e->id),
                           String_chars(w_ctx->m->id));

  switch (p->type) {
  case POSITION_TYPE_LONG:
    if (t->p_short.id == NULL) {
      min_nanos = w_ctx->m_cnf->open_minnanos;
      max_nanos = w_ctx->m_cnf->open_maxnanos;

      if (db) {
        if (min_nanos == NULL && !stats->candle_avg_null)
          min_nanos = stats->candle_avg;

        Numeric_copy_to(!stats->open_avg_null ? stats->open_avg
                                              : w_ctx->m_cnf->wnanos,
                        stats_to);
      }
    } else {
      min_nanos = w_ctx->m_cnf->close_minnanos;
      max_nanos = w_ctx->m_cnf->close_maxnanos;

      if (db) {
        if (min_nanos == NULL && !stats->candle_avg_null) {
          Numeric_mul_to(stats->candle_avg, Numeric_e, r0);
          min_nanos = r0;
        }

        Numeric_copy_to(!stats->close_avg_null ? stats->close_avg
                                               : w_ctx->m_cnf->wnanos,
                        stats_to);
      }
    }
    break;
  case POSITION_TYPE_SHORT:
    if (t->p_long.id == NULL) {
      min_nanos = w_ctx->m_cnf->open_minnanos;
      max_nanos = w_ctx->m_cnf->open_maxnanos;

      if (db) {
        if (min_nanos == NULL && !stats->candle_avg_null)
          min_nanos = stats->candle_avg;

        Numeric_copy_to(!stats->open_avg_null ? stats->open_avg
                                              : w_ctx->m_cnf->wnanos,
                        stats_to);
      }
    } else {
      min_nanos = w_ctx->m_cnf->close_minnanos;
      max_nanos = w_ctx->m_cnf->close_maxnanos;

      if (min_nanos == NULL && !stats->candle_avg_null) {
        Numeric_mul_to(stats->candle_avg, Numeric_e, r0);
        min_nanos = r0;
      }

      Numeric_copy_to(!stats->close_avg_null ? stats->close_avg
                                             : w_ctx->m_cnf->wnanos,
                      stats_to);
    }
    break;
  default:
    panic();
  }

  Numeric_add_to(sample->nanos, stats_to, p->pnanos);
  Numeric_mul_to(stats_to, p->cl_factor, factor_to);

  if (min_nanos != NULL && Numeric_cmp(min_nanos, factor_to) > 0)
    Numeric_copy_to(min_nanos, factor_to);

  if (max_nanos != NULL && Numeric_cmp(max_nanos, factor_to) < 0)
    Numeric_copy_to(max_nanos, factor_to);

  Numeric_sub_to(sample->nanos, p->cnanos, age);
  Numeric_sub_to(factor_to, age, total_to);

  if (Numeric_cmp(total_to, Numeric_0) > 0) {
    samples_per_nano(r0, samples);
    Numeric_mul_to(r0, total_to, p->cl_samples);
  } else
    Numeric_copy_to(Numeric_1, p->cl_samples);
}

static void position_maintain(const struct worker_ctx *restrict const w_ctx,
                              struct Trade *restrict const t,
                              struct Position *restrict const p,
                              const struct Array *restrict const samples,
                              const struct Sample *restrict const sample,
                              struct Order *restrict order) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const m = tls->position_maintain.m;
  const bool poll = Numeric_cmp(sample->nanos, p->pnanos) > 0;
  const bool free_order = order == NULL;
  bool cancel = false;

  Numeric_dec(p->cl_samples);

  if (!p->filled) {
    if (t->a != NULL)
      cancel = t->a->position_close(w_ctx->db, w_ctx->e, w_ctx->m, t, p);

    if (Numeric_cmp(p->cl_samples, Numeric_1) < 0) {
      cancel = true;

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        wout("%s: %s: Position: Order timed out: %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id));

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
      }
    }
  }

  if (cancel || poll || order != NULL) {
    if (order == NULL)
      order = w_ctx->e->order(w_ctx->m, p->id);

    if (order == NULL) {
      position_timeout(w_ctx, t, p, samples, sample);
      char *restrict const p_info = position_string(w_ctx, t, p);

      werr("%s: %s: Position: Failure syncing order: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(t->id));

      werr("%s: %s: %s\n", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm), p_info);

      heap_free(p_info);
      return;
    }

    if (order->status == ORDER_STATUS_FILLED) {
      position_fill(w_ctx, t, p, order);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);

        if (order->settled)
          wout("%s: %s: Position: Order done: %s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), String_chars(t->id));

        else
          wout("%s: %s: Position: Order filled: %s\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               String_chars(t->id));

        if (order->msg && String_length(order->msg) > 0) {
          wout("%s: %s: Order: %s: %s %s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), position_type_string(p),
               String_chars(p->id), String_chars(order->msg));
        }

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
      }

      position_timeout(w_ctx, t, p, samples, sample);
    } else if (order->status == ORDER_STATUS_OPEN) {
      position_open(w_ctx, t, p, order);

      if (verbose) {
        samples_per_hour(m, samples);
        char *restrict const f_asc = Numeric_to_char_unscaled(p->cl_factor);
        char *restrict const s_asc = Numeric_to_char_unscaled(p->cl_samples);
        char *restrict const m_asc = Numeric_to_char_unscaled(m);
        char *restrict const p_info = position_string(w_ctx, t, p);

        wout("%s: %s: Position: Order open: %s, timeout: %s %s %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id), f_asc, s_asc, m_asc);

        if (order->msg && String_length(order->msg) > 0) {
          wout("%s: %s: Order: %s: %s %s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), position_type_string(p),
               String_chars(p->id), String_chars(order->msg));
        }

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        Numeric_char_free(f_asc);
        Numeric_char_free(s_asc);
        Numeric_char_free(m_asc);
        heap_free(p_info);
      }

      position_timeout(w_ctx, t, p, samples, sample);
    } else if (order->status == ORDER_STATUS_FAILED ||
               order->status == ORDER_STATUS_CANCELLED ||
               order->status == ORDER_STATUS_EXPIRED) {
      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        wout("%s: %s: Position: Order failed, cancelled or expired: %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id));

        if (order->msg && String_length(order->msg) > 0) {
          wout("%s: %s: Order: %s: %s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), position_type_string(p),
               String_chars(order->msg));
        }

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
      }

      position_cancel(w_ctx, t, p);
      goto free;
    } else if (order->status == ORDER_STATUS_PENDING ||
               order->status == ORDER_STATUS_QUEUED ||
               order->status == ORDER_STATUS_CANCEL_QUEUED) {

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        wout("%s: %s: Position: Order pending or queued: %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id));

        if (order->msg && String_length(order->msg) > 0) {
          wout("%s: %s: Order: %s: %s %s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), position_type_string(p),
               String_chars(p->id), String_chars(order->msg));
        }

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
      }

      position_timeout(w_ctx, t, p, samples, sample);
      goto free;
    } else {
      werr("%s: %s: Position: Order status unknown: %s %u\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(t->id), order->status);

      position_timeout(w_ctx, t, p, samples, sample);
      goto free;
    }

    // Recheck after reload.
    if (cancel && p->id != NULL && !(p->done || p->filled)) {
      const bool cancelled = w_ctx->e->order_cancel(w_ctx->m, p->id);
      char *restrict const p_info = position_string(w_ctx, t, p);

      if (!cancelled) {
        werr("%s: %s: Position: Failure cancelling order: %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id));

        werr("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

      } else if (verbose) {
        wout("%s: %s: Position: Order cancelled: %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id));

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);
      }

      heap_free(p_info);
      position_timeout(w_ctx, t, p, samples, sample);
    }
  free:
    if (free_order)
      Order_delete(order);
  }
}

static void position_trigger(const struct worker_ctx *restrict const w_ctx,
                             struct Trade *restrict const t,
                             struct Position *restrict const p,
                             const struct Array *restrict const samples,
                             const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const sr = tls->position_trigger.sr;
  bool sl = false;
  bool tp = false;
  bool tl = false;

  switch (p->type) {
  case POSITION_TYPE_LONG:
    if (Numeric_cmp(sample->price, p->sl_price) >= 0)
      sl = true;

    if (Numeric_cmp(sample->price, p->tp_price) >= 0)
      tp = true;

    break;
  case POSITION_TYPE_SHORT:
    if (Numeric_cmp(sample->price, p->sl_price) <= 0)
      sl = true;

    if (Numeric_cmp(sample->price, p->tp_price) <= 0)
      tp = true;

    break;
  default:
    panic();
  }

  if (t->a != NULL)
    tl = t->a->position_close(w_ctx->db, w_ctx->e, w_ctx->m, t, p);

  if (sl) {
    if (!p->sl_trg.set) {
      p->sl_trg.set = true;
      p->sl_trg.cnt++;
      Numeric_copy_to(sample->nanos, p->sl_trg.nanos);
      Numeric_copy_to(sample->price, p->sl_trg.price);

      if (w_ctx->m_cnf->sl_dlnanos != NULL) {
        samples_per_nano(sr, samples);
        Numeric_mul_to(sr, w_ctx->m_cnf->sl_dlnanos, p->sl_samples);
      } else
        Numeric_copy_to(Numeric_1, p->sl_samples);

      position_state_save(w_ctx->db, t, p);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        char *restrict const delay = Numeric_to_char_unscaled(p->sl_samples);
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        if (w_ctx->m_cnf->sl_dlcnt != 0)
          wout("%s: %s: Position: Entering stop loss(%" PRIuMAX
               "): %s 1%s@%s%s, stop-loss-delay: %s tickers, stop-loss-delays: "
               "%" PRIuMAX "\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay,
               w_ctx->m_cnf->sl_dlcnt);
        else
          wout("%s: %s: Position: Entering stop loss(%" PRIuMAX
               "): %s 1%s@%s%s, stop-loss-delay: %s tickers\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
        Numeric_char_free(delay);
        Numeric_char_free(s_pr);
      }
    } else if (w_ctx->m_cnf->sl_dlnanos != NULL)
      Numeric_dec(p->sl_samples);
  } else if (p->sl_trg.set) {
    p->sl_trg.set = false;
    Numeric_copy_to(Numeric_0, p->sl_trg.nanos);
    Numeric_copy_to(Numeric_0, p->sl_trg.price);

    position_state_save(w_ctx->db, t, p);

    if (verbose) {
      char *restrict const p_info = position_string(w_ctx, t, p);
      char *restrict const delay = Numeric_to_char_unscaled(p->sl_samples);
      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      if (w_ctx->m_cnf->sl_dlcnt != 0)
        wout("%s: %s: Position: Leaving stop loss(%" PRIuMAX
             "): %s 1%s@%s%s, stop-loss-delay: %s tickers, stop-loss-delays: "
             "%" PRIuMAX "\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
             s_pr, String_chars(w_ctx->m->q_id), delay, w_ctx->m_cnf->sl_dlcnt);
      else
        wout("%s: %s: Position: Leaving stop loss(%" PRIuMAX
             "): %s 1%s@%s%s, stop-loss-delay: %s tickers\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
             s_pr, String_chars(w_ctx->m->q_id), delay);

      wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm), p_info);

      heap_free(p_info);
      Numeric_char_free(delay);
      Numeric_char_free(s_pr);
    }
  }

  if (tp) {
    if (!p->tp_trg.set) {
      p->tp_trg.set = true;
      p->tp_trg.cnt++;
      Numeric_copy_to(sample->nanos, p->tp_trg.nanos);
      Numeric_copy_to(sample->price, p->tp_trg.price);

      if (w_ctx->m_cnf->tp_dlnanos != NULL) {
        samples_per_nano(sr, samples);
        Numeric_mul_to(sr, w_ctx->m_cnf->tp_dlnanos, p->tp_samples);
      } else
        Numeric_copy_to(Numeric_1, p->tp_samples);

      position_state_save(w_ctx->db, t, p);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        char *restrict const delay = Numeric_to_char_unscaled(p->tp_samples);
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        if (w_ctx->m_cnf->tp_dlcnt != 0)
          wout("%s: %s: Position: Entering take profit(%" PRIuMAX
               "): %s 1%s@%s%s, take-profit-delay: %s tickers, "
               "take-profit-delays: %" PRIuMAX "\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->tp_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay,
               w_ctx->m_cnf->tp_dlcnt);
        else
          wout("%s: %s: Position: Entering take profit(%" PRIuMAX
               "): %s 1%s@%s%s, take-profit-delay: %s tickers\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->tp_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
        Numeric_char_free(delay);
        Numeric_char_free(s_pr);
      }
    } else if (w_ctx->m_cnf->tp_dlnanos != NULL)
      Numeric_dec(p->tp_samples);
  } else if (p->tp_trg.set) {
    p->tp_trg.set = false;
    Numeric_copy_to(Numeric_0, p->tp_trg.nanos);
    Numeric_copy_to(Numeric_0, p->tp_trg.price);

    position_state_save(w_ctx->db, t, p);

    if (verbose) {
      char *restrict const p_info = position_string(w_ctx, t, p);
      char *restrict const delay = Numeric_to_char_unscaled(p->tp_samples);
      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      if (w_ctx->m_cnf->tp_dlcnt != 0)
        wout("%s: %s: Position: Leaving take profit(%" PRIuMAX
             "): %s 1%s@%s%s, take-profit-delay: %s tickers, "
             "take-profit-delays: %" PRIuMAX "\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             p->tp_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
             s_pr, String_chars(w_ctx->m->q_id), delay, w_ctx->m_cnf->tp_dlcnt);
      else
        wout("%s: %s: Position: Leaving take profit(%" PRIuMAX
             "): %s 1%s@%s%s, take-profit-delay: %s tickers\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             p->tp_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
             s_pr, String_chars(w_ctx->m->q_id), delay);

      wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm), p_info);

      heap_free(p_info);
      Numeric_char_free(delay);
      Numeric_char_free(s_pr);
    }

    if (p->sl_trg.set) {
      Numeric_copy_to(sample->nanos, p->sl_trg.nanos);
      Numeric_copy_to(sample->price, p->sl_trg.price);
      p->sl_trg.cnt++;

      if (w_ctx->m_cnf->sl_dlnanos != NULL) {
        samples_per_nano(sr, samples);
        Numeric_mul_to(sr, w_ctx->m_cnf->sl_dlnanos, p->sl_samples);
      } else
        Numeric_copy_to(Numeric_1, p->sl_samples);

      position_state_save(w_ctx->db, t, p);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        char *restrict const delay = Numeric_to_char_unscaled(p->sl_samples);
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        if (w_ctx->m_cnf->sl_dlcnt != 0)
          wout("%s: %s: Position: Reentering stop loss(%" PRIuMAX
               "): %s 1%s@%s%s, stop-loss-delay: %s tickers, stop-loss-delays: "
               "%" PRIuMAX "\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay,
               w_ctx->m_cnf->sl_dlcnt);
        else
          wout("%s: %s: Position: Reentering stop loss(%" PRIuMAX
               "): %s 1%s@%s%s, stop-loss-delay: %s tickers\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
        Numeric_char_free(delay);
        Numeric_char_free(s_pr);
      }
    }
  }

  if (tl) {
    if (!p->tl_trg.set) {
      p->tl_trg.set = true;
      p->tl_trg.cnt++;
      Numeric_copy_to(sample->nanos, p->tl_trg.nanos);
      Numeric_copy_to(sample->price, p->tl_trg.price);

      if (w_ctx->m_cnf->tl_dlnanos != NULL) {
        samples_per_nano(sr, samples);
        Numeric_mul_to(sr, w_ctx->m_cnf->tl_dlnanos, p->tl_samples);
      } else
        Numeric_copy_to(Numeric_1, p->tl_samples);

      position_state_save(w_ctx->db, t, p);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        char *restrict const delay = Numeric_to_char_unscaled(p->tl_samples);
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        if (w_ctx->m_cnf->tl_dlcnt != 0)
          wout("%s: %s: Position: Entering take loss(%" PRIuMAX
               "): %s 1%s@%s%s, take-loss-delay: %s tickers, take-loss-delays: "
               "%" PRIuMAX "\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->tl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay,
               w_ctx->m_cnf->tl_dlcnt);
        else
          wout("%s: %s: Position: Entering take loss(%" PRIuMAX
               "): %s 1%s@%s%s, take-loss-delay: %s tickers\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->tl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
        Numeric_char_free(s_pr);
        Numeric_char_free(delay);
      }
    } else
      Numeric_dec(p->tl_samples);
  } else if (p->tl_trg.set) {
    p->tl_trg.set = false;
    Numeric_copy_to(Numeric_0, p->tl_trg.nanos);
    Numeric_copy_to(Numeric_0, p->tl_trg.price);

    position_state_save(w_ctx->db, t, p);

    if (verbose) {
      char *restrict const p_info = position_string(w_ctx, t, p);
      char *restrict const delay = Numeric_to_char_unscaled(p->tl_samples);
      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      if (w_ctx->m_cnf->tl_dlcnt != 0)
        wout("%s: %s: Position: Leaving take loss(%" PRIuMAX
             "): %s 1%s@%s%s, take-loss-delay: %s tickers, take-loss-delays: "
             "%" PRIuMAX "\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             p->tl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
             s_pr, String_chars(w_ctx->m->q_id), delay, w_ctx->m_cnf->tl_dlcnt);
      else
        wout("%s: %s: Position: Leaving take loss(%" PRIuMAX
             "): %s 1%s@%s%s, take-loss-delay: %s tickers\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             p->tl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
             s_pr, String_chars(w_ctx->m->q_id), delay);

      wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm), p_info);

      heap_free(p_info);
      Numeric_char_free(s_pr);
      Numeric_char_free(delay);
    }

    if (p->sl_trg.set) {
      Numeric_copy_to(sample->nanos, p->sl_trg.nanos);
      Numeric_copy_to(sample->price, p->sl_trg.price);
      p->sl_trg.cnt++;

      if (w_ctx->m_cnf->sl_dlnanos != NULL) {
        samples_per_nano(sr, samples);
        Numeric_mul_to(sr, w_ctx->m_cnf->sl_dlnanos, p->sl_samples);
      } else
        Numeric_copy_to(Numeric_1, p->sl_samples);

      position_state_save(w_ctx->db, t, p);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        char *restrict const delay = Numeric_to_char_unscaled(p->sl_samples);
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        if (w_ctx->m_cnf->sl_dlcnt != 0)
          wout("%s: %s: Position: Reentering stop loss(%" PRIuMAX
               "): %s 1%s@%s%s, stop-loss-delay: %s tickers, stop-loss-delays: "
               "%" PRIuMAX "\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay,
               w_ctx->m_cnf->sl_dlcnt);
        else
          wout("%s: %s: Position: Reentering stop loss(%" PRIuMAX
               "): %s 1%s@%s%s, stop-loss-delay: %s tickers\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->sl_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
        Numeric_char_free(delay);
        Numeric_char_free(s_pr);
      }
    }

    if (p->tp_trg.set) {
      Numeric_copy_to(sample->nanos, p->tp_trg.nanos);
      Numeric_copy_to(sample->price, p->tp_trg.price);
      p->tp_trg.cnt++;

      if (w_ctx->m_cnf->tp_dlnanos != NULL) {
        samples_per_nano(sr, samples);
        Numeric_mul_to(sr, w_ctx->m_cnf->tp_dlnanos, p->tp_samples);
      } else
        Numeric_copy_to(Numeric_1, p->tp_samples);

      position_state_save(w_ctx->db, t, p);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, p);
        char *restrict const delay = Numeric_to_char_unscaled(p->tp_samples);
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        if (w_ctx->m_cnf->tp_dlcnt != 0)
          wout("%s: %s: Position: Reentering take profit(%" PRIuMAX
               "): %s 1%s@%s%s, take-profit-delay: %s tickers, "
               "take-profit-delays: %" PRIuMAX "\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->tp_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay,
               w_ctx->m_cnf->tp_dlcnt);
        else
          wout("%s: %s: Position: Reentering take profit(%" PRIuMAX
               "): %s 1%s@%s%s, take-profit-delay: %s tickers\n",
               String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
               p->tp_trg.cnt, String_chars(t->id), String_chars(w_ctx->m->b_id),
               s_pr, String_chars(w_ctx->m->q_id), delay);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
        Numeric_char_free(delay);
        Numeric_char_free(s_pr);
      }
    }
  }
}

static void position_trade(const struct worker_ctx *restrict const w_ctx,
                           struct Trade *restrict const t,
                           struct Position *restrict const p,
                           const struct Array *restrict const samples,
                           const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const o_pr = tls->position_trade.o_pr;
  struct Numeric *restrict const r0 = tls->position_trade.r0;
  void *const *items;

  position_pricing(w_ctx, t, p, false);
  position_trigger(w_ctx, t, p, samples, sample);

  const char *restrict tr_info;
  const struct Numeric *restrict tr_nanos;

  if (p->tp_trg.set) {
    if (Numeric_cmp(p->tp_samples, Numeric_1) < 0 ||
        (w_ctx->m_cnf->tp_dlcnt != 0 &&
         p->tp_trg.cnt > w_ctx->m_cnf->tp_dlcnt)) {
      tr_info = "Take profit";
      tr_nanos = p->tp_trg.nanos;
      Numeric_copy_to(p->tp_trg.price, o_pr);
      goto trade;
    } else
      return;
  }

  if (p->sl_trg.set) {
    if (Numeric_cmp(p->sl_samples, Numeric_1) < 0 ||
        (w_ctx->m_cnf->sl_dlcnt != 0 &&
         p->sl_trg.cnt > w_ctx->m_cnf->sl_dlcnt)) {
      tr_info = "Stop loss";
      tr_nanos = p->sl_trg.nanos;
      Numeric_copy_to(p->sl_trg.price, o_pr);
      goto trade;
    } else
      return;
  }

  if (p->tl_trg.set) {
    if (Numeric_cmp(p->tl_samples, Numeric_1) < 0 ||
        (w_ctx->m_cnf->tl_dlcnt != 0 &&
         p->tl_trg.cnt > w_ctx->m_cnf->tl_dlcnt)) {
      tr_info = "Take loss";
      tr_nanos = p->tl_trg.nanos;
      Numeric_copy_to(p->tl_trg.price, o_pr);
      goto trade;
    } else
      return;
  }

  return;

trade:
  if (Numeric_cmp(tr_nanos, sample->nanos) == 0)
    return;

  const char *restrict ac_info;
  switch (p->type) {
  case POSITION_TYPE_LONG:
    ac_info = "Close long";
    // Long: Sell at highest price since trigger.
    items = Array_items(samples);
    for (size_t i = Array_size(samples); i-- > 0;) {
      const struct Sample *restrict const s = items[i];
      if (Numeric_cmp(s->nanos, tr_nanos) > 0 &&
          Numeric_cmp(s->price, o_pr) > 0)
        Numeric_copy_to(s->price, o_pr);
    }

    // Apply exchange limits
    if (w_ctx->m->q_max_opt != NULL) {
      Numeric_mul_to(p->b_filled, o_pr, r0);

      if (Numeric_cmp(r0, w_ctx->m->q_max_opt) > 0) {
        /*
         * o_pr * b <= q_max_opt
         * => o_pr <= q_max_opt / b
         */
        Numeric_div_to(w_ctx->m->q_max_opt, p->b_filled, r0);

        if (verbose) {
          char *restrict const pr = Numeric_to_char(o_pr, w_ctx->m->p_sc);
          char *restrict const limit = Numeric_to_char(r0, w_ctx->m->p_sc);
          wout("%s: %s: Limit: 1%s@%s%s>1%s@%s%s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), String_chars(w_ctx->m->b_id), pr,
               String_chars(w_ctx->m->q_id), String_chars(w_ctx->m->b_id),
               limit, String_chars(w_ctx->m->q_id));
          Numeric_char_free(pr);
          Numeric_char_free(limit);
        }

        Numeric_copy_to(r0, o_pr);
      }
    }

    break;
  case POSITION_TYPE_SHORT:
    ac_info = "Close short";
    // Short: Buy at lowest price since trigger.
    items = Array_items(samples);
    for (size_t i = Array_size(samples); i-- > 0;) {
      const struct Sample *restrict const s = items[i];
      if (Numeric_cmp(s->nanos, tr_nanos) > 0 &&
          Numeric_cmp(s->price, o_pr) < 0)
        Numeric_copy_to(s->price, o_pr);
    }

    // Apply exchange limits
    if (w_ctx->m->q_min_opt != NULL) {
      Numeric_mul_to(p->b_filled, o_pr, r0);

      if (Numeric_cmp(r0, w_ctx->m->q_min_opt) < 0) {
        /*
         * o_pr * b >= q_min_opt
         * => o_pr >= q_min_opt / b
         */
        Numeric_div_to(w_ctx->m->q_min_opt, p->b_filled, r0);

        if (verbose) {
          char *restrict const pr = Numeric_to_char(o_pr, w_ctx->m->p_sc);
          char *restrict const limit = Numeric_to_char(r0, w_ctx->m->p_sc);
          wout("%s: %s: Limit: 1%s@%s%s<1%s@%s%s\n", String_chars(w_ctx->e->nm),
               String_chars(w_ctx->m->nm), String_chars(w_ctx->m->b_id), pr,
               String_chars(w_ctx->m->q_id), String_chars(w_ctx->m->b_id),
               limit, String_chars(w_ctx->m->q_id));
          Numeric_char_free(pr);
          Numeric_char_free(limit);
        }

        Numeric_copy_to(r0, o_pr);
      }
    }

    break;
  default:
    panic();
  }

  // Ensure price is a multiple of the price increment
  Numeric_div_to(o_pr, w_ctx->m->p_inc, r0);
  Numeric_scale(r0, 0);
  if (Numeric_cmp(r0, Numeric_0) == 0)
    Numeric_copy_to(Numeric_1, r0);
  Numeric_mul_to(r0, w_ctx->m->p_inc, o_pr);
  Numeric_scale(o_pr, w_ctx->m->p_sc);

  struct Account *restrict const qa = w_ctx->e->account(w_ctx->m->qa_id);

  if (qa == NULL) {
    werr("%s: %s: Account: Failure syncing quote account: %s\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         String_chars(w_ctx->m->qa_id));

    return;
  }

  struct Account *restrict const ba = w_ctx->e->account(w_ctx->m->ba_id);

  if (ba == NULL) {
    werr("%s: %s: Account: Failure syncing base account: %s\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         String_chars(w_ctx->m->ba_id));

    Account_delete(qa);
    return;
  }

  if (!(qa->is_active && qa->is_ready) || !(ba->is_active && ba->is_ready)) {
    Account_delete(qa);
    Account_delete(ba);
    return;
  }

  Account_delete(qa);
  Account_delete(ba);

  char *restrict const b = Numeric_to_char(p->b_filled, w_ctx->m->b_sc);
  char *restrict const pr = Numeric_to_char(o_pr, w_ctx->m->p_sc);

  if (verbose) {
    char *restrict const p_info = position_string(w_ctx, t, p);
    char *restrict const q_return =
        Numeric_to_char(t->q_return, w_ctx->m->q_sc);

    wout("%s: %s: Position: %s: %s: %s %s%s@%s%s, return: %s%s\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), ac_info,
         tr_info, String_chars(t->id), b, String_chars(w_ctx->m->b_id), pr,
         String_chars(w_ctx->m->q_id), q_return, String_chars(w_ctx->m->q_id));

    wout("%s: %s: %s\n", String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         p_info);

    Numeric_char_free(q_return);
    heap_free(p_info);
  }

  struct String *restrict o_id;
  struct Position *restrict o_p;
  switch (p->type) {
  case POSITION_TYPE_LONG:
    o_id = w_ctx->e->order_supply(w_ctx->m, b, pr);
    if (o_id == NULL) {
      werr("%s: %s: Position: %s: %s: Failure creating sell order: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), ac_info,
           tr_info, String_chars(t->id));

      goto ret;
    }
    t->p_short.id = o_id;
    Numeric_copy_to(o_pr, t->p_short.price);
    Numeric_copy_to(p->b_filled, t->p_short.b_ordered);
    position_create(w_ctx, t, &t->p_short);
    position_timeout(w_ctx, t, &t->p_short, samples, sample);
    o_p = &t->p_short;
    break;
  case POSITION_TYPE_SHORT:
    o_id = w_ctx->e->order_demand(w_ctx->m, b, pr);
    if (o_id == NULL) {
      werr("%s: %s: Position: %s: %s: Failure creating buy order: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), ac_info,
           tr_info, String_chars(t->id));

      goto ret;
    }
    t->p_long.id = o_id;
    Numeric_copy_to(o_pr, t->p_long.price);
    Numeric_copy_to(p->b_filled, t->p_long.b_ordered);
    position_create(w_ctx, t, &t->p_long);
    position_timeout(w_ctx, t, &t->p_long, samples, sample);
    o_p = &t->p_long;
    break;
  default:
    panic();
  }

  if (verbose) {
    char *restrict const o_info = position_string(w_ctx, t, o_p);
    wout("%s: %s: %s\n", String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         o_info);
    heap_free(o_info);
  }
ret:
  Numeric_char_free(b);
  Numeric_char_free(pr);
}

static const struct {
  char *restrict const dbname;
  enum trade_status status;
} db_trade_status[] = {{"BUYING", TRADE_STATUS_BUYING},
                       {"BOUGHT", TRADE_STATUS_BOUGHT},
                       {"SELLING", TRADE_STATUS_SELLING},
                       {"SOLD", TRADE_STATUS_SOLD}};

static inline enum trade_status
trade_status(const char *restrict const dbname) {
  for (size_t i = nitems(db_trade_status); i-- > 0;)
    if (!strcmp(db_trade_status[i].dbname, dbname))
      return db_trade_status[i].status;

  panic();
}

static void trade_timeout(const struct worker_ctx *restrict const w_ctx,
                          struct Trade *restrict t,
                          const struct Array *restrict const samples,
                          const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const r0 = tls->trade_timeout.r0;
  const struct Numeric *restrict const vwin_max_ns =
      Array_tail(volatility_windows);

  samples_per_nano(r0, samples);
  Numeric_mul_to(r0,
                 Numeric_cmp(w_ctx->m_cnf->wnanos, vwin_max_ns) > 0
                     ? vwin_max_ns
                     : w_ctx->m_cnf->wnanos,
                 t->pr_samples);
}

static void trade_create(const struct worker_ctx *restrict const w_ctx,
                         struct Trade *restrict const t,
                         const struct Array *restrict const samples,
                         const struct Sample *restrict const sample) {
  trade_timeout(w_ctx, t, samples, sample);

  Numeric_copy_to(Numeric_e, t->p_long.cl_factor);
  Numeric_copy_to(Numeric_e, t->p_short.cl_factor);

  // XXX: Calls db_stats(...) again.
  position_timeout(w_ctx, t, &t->p_long, samples, sample);
  position_timeout(w_ctx, t, &t->p_short, samples, sample);
}

static void trade_pricing(const struct worker_ctx *restrict const w_ctx,
                          struct Trade *restrict const t,
                          struct Array *restrict const samples,
                          const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const ef_pc = tls->trade_pricing.ef_pc;
  struct Numeric *restrict const r0 = tls->trade_pricing.r0;
  const struct Pricing *restrict const pricing = w_ctx->e->pricing(w_ctx->m);

  if (pricing == NULL) {
    if (!(TRADE_IS_ENQUEUED(t) || TRADE_IS_DELETED(t)))
      TRADE_RESET(t);

    werr("%s: %s: Pricing: Failure requesting pricing\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm));
    return;
  }

  Numeric_copy_to(pricing->ef_pc, ef_pc);
  struct String *restrict const pr_nm = String_copy(pricing->nm);
  mutex_unlock(pricing->mtx);

  if (Numeric_cmp(t->fee_pc, ef_pc) >= 0 &&
      Numeric_cmp(t->pr_samples, Numeric_0) > 0 && TRADE_IS_READY(t))
    goto ret;

  if (!(TRADE_IS_ENQUEUED(t) || TRADE_IS_DELETED(t)))
    trade_timeout(w_ctx, t, samples, sample);

  Numeric_copy_to(ef_pc, t->fee_pc);
  Numeric_div_to(t->fee_pc, Numeric_100, r0);
  Numeric_add_to(r0, Numeric_1, t->fee_pf);

  if (w_ctx->m_cnf->v_pc == NULL) {
    if (!(TRADE_IS_ENQUEUED(t) || TRADE_IS_DELETED(t))) {
      TRADE_SET_ENQUEUED(t);
      trade_volatility_enqueue(w_ctx->e, w_ctx->m, t);
    }
    goto ret;
  } else
    Numeric_copy_to(w_ctx->m_cnf->v_pc, t->tp_pc);

  if (verbose) {
    char *restrict const fee = Numeric_to_char_unscaled(t->fee_pc);
    char *restrict const v = Numeric_to_char_unscaled(t->tp_pc);

    wout("%s: %s: Pricing: name: %s, fee: %s%%, volatility: %s%%\n",
         String_chars(pr_nm), String_chars(w_ctx->e->nm),
         String_chars(w_ctx->m->nm), fee, v);

    Numeric_char_free(fee);
    Numeric_char_free(v);
  }

  Numeric_div_to(t->tp_pc, Numeric_100, r0);
  Numeric_add_to(r0, Numeric_1, t->tp_pf);
ret:
  String_delete(pr_nm);
}

static void trade_bet(const struct worker_ctx *restrict const w_ctx,
                      struct Trade *restrict const t,
                      const struct Array *restrict const samples,
                      const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const b_avail = tls->trade_bet.b_avail;
  struct Numeric *restrict const q_avail = tls->trade_bet.q_avail;
  struct Numeric *restrict const q_costs = tls->trade_bet.q_costs;
  struct Numeric *restrict const q_ordered = tls->trade_bet.q_ordered;
  struct Numeric *restrict const q_fees = tls->trade_bet.q_fees;
  struct Numeric *restrict const r0 = tls->trade_bet.r0;
  struct db_balance_rec *restrict const hold = tls->trade_bet.hold;
  struct Position *restrict const p =
      t->a != NULL ? t->a->position_open(w_ctx->db, w_ctx->e, w_ctx->m, t,
                                         samples, sample)
                   : NULL;

  if (p != NULL) {
    Numeric_sub_to(t->open_cd.cnanos, t->open_cd.onanos, r0);
    db_stats_candle_duration(w_ctx->db, String_chars(w_ctx->e->id),
                             String_chars(w_ctx->m->id), w_ctx->m_cnf->wnanos,
                             r0);

    if (!t->open_trg.set) {
      t->open_trg.set = true;
      t->open_trg.cnt++;
      Numeric_copy_to(sample->nanos, t->open_trg.nanos);
      Numeric_copy_to(sample->price, t->open_trg.price);

      if (verbose) {
        char *restrict const s_pr =
            Numeric_to_char(sample->price, w_ctx->m->p_sc);

        wout("%s: %s: Entering open(%" PRIuMAX "): 1%s@%s%s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             t->open_trg.cnt, String_chars(w_ctx->m->b_id), s_pr,
             String_chars(w_ctx->m->q_id));

        Numeric_char_free(s_pr);
      }
    }
  } else if (t->open_trg.set) {
    t->open_trg.set = false;
    Numeric_copy_to(Numeric_0, t->open_trg.nanos);
    Numeric_copy_to(Numeric_0, t->open_trg.price);

    if (verbose) {
      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      wout("%s: %s: Leaving open(%" PRIuMAX "): 1%s@%s%s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           t->open_trg.cnt, String_chars(w_ctx->m->b_id), s_pr,
           String_chars(w_ctx->m->q_id));

      Numeric_char_free(s_pr);
    }
  }

  if (!t->open_trg.set)
    return;

  struct Account *restrict const q_acct = w_ctx->e->account(w_ctx->m->qa_id);

  if (q_acct == NULL) {
    werr("%s: %s: Account: Failure syncing quote account: %s\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         String_chars(w_ctx->m->qa_id));

    return;
  }

  struct Account *restrict const b_acct = w_ctx->e->account(w_ctx->m->ba_id);

  if (b_acct == NULL) {
    werr("%s: %s: Account: Failure syncing base account: %s\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         String_chars(w_ctx->m->ba_id));

    Account_delete(q_acct);
    return;
  }

  if (!(q_acct->is_active && q_acct->is_ready) ||
      !(b_acct->is_active && b_acct->is_ready)) {

    if (verbose) {
      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      wout("%s: %s: Leaving open(%" PRIuMAX "): 1%s@%s%s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           t->open_trg.cnt, String_chars(w_ctx->m->b_id), s_pr,
           String_chars(w_ctx->m->q_id));

      Numeric_char_free(s_pr);
    }

    Account_delete(q_acct);
    Account_delete(b_acct);
    trigger_reset(&t->open_trg);
    return;
  }

  position_pricing(w_ctx, t, p, true);

  db_trades_hold(hold, w_ctx->db, String_chars(w_ctx->e->id),
                 String_chars(w_ctx->m->q_id), String_chars(w_ctx->m->b_id));

  Numeric_sub_to(b_acct->avail, hold->b, b_avail);
  Numeric_sub_to(q_acct->avail, hold->q, q_avail);

  Account_delete(q_acct);
  Account_delete(b_acct);

  Numeric_mul_to(p->b_ordered, p->price, q_ordered);
  Numeric_scale(q_ordered, w_ctx->m->q_sc);
  Numeric_sub_to(t->fee_pf, Numeric_1, r0);
  Numeric_mul_to(r0, q_ordered, q_fees);
  Numeric_scale(q_fees, w_ctx->m->q_sc);

  /*
   * Calculating costs in advance is impossible because of the future being
   * unpredictable. Two times the fee in quote at the current price from ninety
   * percent of the currently available quote account balance is reserved to try
   * to ensure positions can get opened or closed without running out of funds.
   * "INSUFFICIENT_FUND" kind of messages indicate this logic failed to
   * compensate market movements and manual maintenance is required by either
   * supplying funds, updating the "STATUS" column of the "TRADES" table of the
   * corresponding position to "SUSPENDED" and restarting the application, or by
   * manually inspecting market recovery.
   */
  Numeric_mul_to(Numeric_2, q_fees, q_costs);
  Numeric_mul_to(q_avail, ninety_percent_factor, r0);
  Numeric_sub_to(r0, q_costs, q_avail);

  char *restrict const b = Numeric_to_char(p->b_ordered, w_ctx->m->b_sc);
  char *restrict const pr = Numeric_to_char(p->price, w_ctx->m->p_sc);

  switch (p->type) {
  case POSITION_TYPE_LONG: {
    if (Numeric_cmp(q_avail, q_ordered) < 0) {
      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      char *restrict const q_return =
          Numeric_to_char(t->q_return, w_ctx->m->q_sc);

      char *restrict const r = Numeric_to_char(q_ordered, w_ctx->m->q_sc);
      char *restrict const a = Numeric_to_char(q_avail, w_ctx->m->q_sc);
      char *restrict const c = candle_string(
          &t->open_cd, String_chars(w_ctx->m->q_id), w_ctx->m->p_sc);

      werr("%s: %s: Open long: Insufficient funds: %s%s@%s%s "
           "%s%s>%s%s, return: %s%s, candle: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), b,
           String_chars(w_ctx->m->b_id), pr, String_chars(w_ctx->m->q_id), r,
           String_chars(w_ctx->m->q_id), a, String_chars(w_ctx->m->q_id),
           q_return, String_chars(w_ctx->m->q_id), c);

      if (verbose)
        wout("%s: %s: Leaving open(%" PRIuMAX "): 1%s@%s%s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             t->open_trg.cnt, String_chars(w_ctx->m->b_id), s_pr,
             String_chars(w_ctx->m->q_id));

      Numeric_char_free(s_pr);
      Numeric_char_free(q_return);
      Numeric_char_free(r);
      Numeric_char_free(a);
      heap_free(c);

      trigger_reset(&t->open_trg);
      Numeric_copy_to(Numeric_0, t->pr_samples);
      goto ret;
    }

    if (verbose) {
      char *restrict const q_return =
          Numeric_to_char(t->q_return, w_ctx->m->q_sc);

      char *restrict const c = candle_string(
          &t->open_cd, String_chars(w_ctx->m->q_id), w_ctx->m->p_sc);

      wout("%s: %s: Open long: %s%s@%s%s, return: %s%s, candle: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), b,
           String_chars(w_ctx->m->b_id), pr, String_chars(w_ctx->m->q_id),
           q_return, String_chars(w_ctx->m->q_id), c);

      Numeric_char_free(q_return);
      heap_free(c);
    }

    struct String *restrict const o_id =
        w_ctx->e->order_demand(w_ctx->m, b, pr);

    if (o_id == NULL) {
      werr("%s: %s: Open long: Failure creating buy order\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm));

      goto ret;
    }

    p->id = o_id;
    break;
  }
  case POSITION_TYPE_SHORT: {
    if (Numeric_cmp(q_avail, q_fees) < 0 ||
        Numeric_cmp(b_avail, p->b_ordered) < 0) {

      char *restrict const s_pr =
          Numeric_to_char(sample->price, w_ctx->m->p_sc);

      char *restrict const q_return =
          Numeric_to_char(t->q_return, w_ctx->m->q_sc);

      char *restrict const qr = Numeric_to_char(q_fees, w_ctx->m->q_sc);
      char *restrict const qa = Numeric_to_char(q_avail, w_ctx->m->q_sc);
      char *restrict const ba = Numeric_to_char(b_avail, w_ctx->m->b_sc);
      char *restrict const c = candle_string(
          &t->open_cd, String_chars(w_ctx->m->q_id), w_ctx->m->p_sc);

      werr("%s: %s: Open short: Insufficient funds: %s%s@%s%s %s%s>%s%s "
           "%s%s>%s%s, return: %s%s, candle: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), b,
           String_chars(w_ctx->m->b_id), pr, String_chars(w_ctx->m->q_id), qr,
           String_chars(w_ctx->m->q_id), qa, String_chars(w_ctx->m->q_id), b,
           String_chars(w_ctx->m->b_id), ba, String_chars(w_ctx->m->b_id),
           q_return, String_chars(w_ctx->m->q_id), c);

      if (verbose)
        wout("%s: %s: Leaving open(%" PRIuMAX "): 1%s@%s%s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             t->open_trg.cnt, String_chars(w_ctx->m->b_id), s_pr,
             String_chars(w_ctx->m->q_id));

      Numeric_char_free(s_pr);
      Numeric_char_free(q_return);
      Numeric_char_free(qr);
      Numeric_char_free(qa);
      Numeric_char_free(ba);
      heap_free(c);

      trigger_reset(&t->open_trg);
      Numeric_copy_to(Numeric_0, t->pr_samples);
      goto ret;
    }

    if (verbose) {
      char *restrict const q_return =
          Numeric_to_char(t->q_return, w_ctx->m->q_sc);

      char *restrict const c = candle_string(
          &t->open_cd, String_chars(w_ctx->m->q_id), w_ctx->m->p_sc);

      wout("%s: %s: Open short: %s%s@%s%s, return: %s%s, candle: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm), b,
           String_chars(w_ctx->m->b_id), pr, String_chars(w_ctx->m->q_id),
           q_return, String_chars(w_ctx->m->q_id), c);

      Numeric_char_free(q_return);
      heap_free(c);
    }

    struct String *restrict const o_id =
        w_ctx->e->order_supply(w_ctx->m, b, pr);

    if (o_id == NULL) {
      werr("%s: %s: Open short: Failure creating sell order\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm));

      goto ret;
    }

    p->id = o_id;
    break;
  }
  default:
    panic();
  }

  position_create(w_ctx, t, p);
  position_timeout(w_ctx, t, p, samples, sample);

  if (verbose) {
    char *restrict const p_info = position_string(w_ctx, t, p);
    wout("%s: %s: %s\n", String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         p_info);

    heap_free(p_info);
  }
ret:
  Numeric_char_free(b);
  Numeric_char_free(pr);
}

static void trade_maintain(const struct worker_ctx *restrict const w_ctx,
                           struct Trade *restrict const t,
                           const struct Array *restrict const samples,
                           const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct Numeric *restrict const q_delta = tls->trade_maintain.q_delta;
  struct Numeric *restrict const q_costs = tls->trade_maintain.q_costs;
  struct Numeric *restrict const q_profit = tls->trade_maintain.q_profit;
  const enum trade_status st = t->status;

  switch (t->status) {
  case TRADE_STATUS_BUYING:
    position_maintain(w_ctx, t, &t->p_long, samples, sample, NULL);
    break;
  case TRADE_STATUS_SELLING:
    position_maintain(w_ctx, t, &t->p_short, samples, sample, NULL);
    break;
  case TRADE_STATUS_BOUGHT:
    position_trade(w_ctx, t, &t->p_long, samples, sample);
    break;
  case TRADE_STATUS_SOLD:
    position_trade(w_ctx, t, &t->p_short, samples, sample);
    break;
  case TRADE_STATUS_NEW:
    trade_bet(w_ctx, t, samples, sample);
    break;
  case TRADE_STATUS_DONE:
    Numeric_add_to(t->p_long.q_fees, t->p_short.q_fees, q_costs);
    Numeric_sub_to(t->p_short.q_filled, t->p_long.q_filled, q_delta);
    Numeric_sub_to(q_delta, q_costs, q_profit);
    char *restrict const v = Numeric_to_char_unscaled(t->tp_pc);
    char *restrict const l_p = Numeric_to_char(t->p_long.price, w_ctx->m->p_sc);
    char *restrict const profit = Numeric_to_char(q_profit, w_ctx->m->q_sc);
    char *restrict const costs = Numeric_to_char(q_costs, w_ctx->m->q_sc);
    char *restrict const b_info = position_string(w_ctx, t, &t->p_long);
    char *restrict const q_info = position_string(w_ctx, t, &t->p_short);
    char *restrict const q_return =
        Numeric_to_char(t->q_return, w_ctx->m->q_sc);

    char *restrict const s_p =
        Numeric_to_char(t->p_short.price, w_ctx->m->p_sc);

    char *restrict const l_b =
        Numeric_to_char(t->p_long.b_filled, w_ctx->m->b_sc);

    char *restrict const s_b =
        Numeric_to_char(t->p_short.b_filled, w_ctx->m->b_sc);

    wout("%s: %s: Position: Orders done: %s %s%s@%s%s->%s%s@%s%s, return: "
         "%s%s, volatility: %s%%, fees: %s%s, outcome: %s%s\n",
         String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         String_chars(t->id), l_b, String_chars(w_ctx->m->b_id), l_p,
         String_chars(w_ctx->m->q_id), s_b, String_chars(w_ctx->m->b_id), s_p,
         String_chars(w_ctx->m->q_id), q_return, String_chars(w_ctx->m->q_id),
         v, costs, String_chars(w_ctx->m->q_id), profit,
         String_chars(w_ctx->m->q_id));

    wout("%s: %s: %s\n", String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         b_info);

    wout("%s: %s: %s\n", String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
         q_info);

    Numeric_char_free(l_p);
    Numeric_char_free(l_b);
    Numeric_char_free(s_p);
    Numeric_char_free(s_b);
    Numeric_char_free(profit);
    Numeric_char_free(costs);
    Numeric_char_free(q_return);
    Numeric_char_free(v);
    heap_free(b_info);
    heap_free(q_info);
    break;
  case TRADE_STATUS_CANCELLED:
    break;
  default:
    panic();
  }

  if (t->status != st)
    trade_maintain(w_ctx, t, samples, sample);
}

static struct Array *trades_load(const struct worker_ctx *restrict const w_ctx,
                                 const struct Array *restrict const samples,
                                 const struct Sample *restrict const sample) {
  const struct abag_tls *restrict const tls = abag_tls();
  struct db_trade_rec *restrict const trade = tls->trades_load.trade;
  void *const *items;

  db_trades_open(w_ctx->db, String_chars(w_ctx->e->id),
                 String_chars(w_ctx->m->id));

  struct Array *restrict const trades = Array_new(128);

  while (db_trades_next(trade, w_ctx->db)) {
    struct Trade *restrict const t = trade_new(w_ctx->e->id, w_ctx->m->id);

    t->id = String_cnew(trade->id);
    Numeric_copy_to(trade->q_return, t->q_return);

    if (verbose)
      wout("%s: %s: Position: %s\n", String_chars(w_ctx->e->nm),
           String_chars(w_ctx->m->nm), String_chars(t->id));

    t->p_long.id = trade->bo_id_null ? NULL : String_cnew(trade->bo_id);

    if (!trade->b_cnanos_null)
      Numeric_copy_to(trade->b_cnanos, t->p_long.cnanos);
    else
      nanos_now(t->p_long.cnanos);

    if (!trade->b_dnanos_null) {
      Numeric_copy_to(trade->b_dnanos, t->p_long.dnanos);
      t->p_long.done = true;
    } else
      t->p_long.done = false;

    if (!trade->b_price_null)
      Numeric_copy_to(trade->b_price, t->p_long.price);

    if (!trade->b_b_ordered_null)
      Numeric_copy_to(trade->b_b_ordered, t->p_long.b_ordered);

    if (!trade->b_b_filled_null) {
      Numeric_copy_to(trade->b_b_filled, t->p_long.b_filled);
      t->p_long.filled = Numeric_cmp(Numeric_0, t->p_long.b_filled) != 0;
    } else
      t->p_long.filled = false;

    if (!trade->b_q_fees_null)
      Numeric_copy_to(trade->b_q_fees, t->p_long.q_fees);

    if (!trade->b_q_filled_null)
      Numeric_copy_to(trade->b_q_filled, t->p_long.q_filled);

    t->p_short.id = trade->so_id_null ? NULL : String_cnew(trade->so_id);

    if (!trade->s_cnanos_null)
      Numeric_copy_to(trade->s_cnanos, t->p_short.cnanos);
    else
      nanos_now(t->p_short.cnanos);

    if (!trade->s_dnanos_null) {
      Numeric_copy_to(trade->s_dnanos, t->p_short.dnanos);
      t->p_short.done = true;
    } else
      t->p_short.done = false;

    if (!trade->s_price_null)
      Numeric_copy_to(trade->s_price, t->p_short.price);

    if (!trade->s_b_ordered_null)
      Numeric_copy_to(trade->s_b_ordered, t->p_short.b_ordered);

    if (!trade->s_b_filled_null) {
      Numeric_copy_to(trade->s_b_filled, t->p_short.b_filled);
      t->p_short.filled = Numeric_cmp(Numeric_0, t->p_short.b_filled) != 0;
    } else
      t->p_short.filled = false;

    if (!trade->s_q_fees_null)
      Numeric_copy_to(trade->s_q_fees, t->p_short.q_fees);

    if (!trade->s_q_filled_null)
      Numeric_copy_to(trade->s_q_filled, t->p_short.q_filled);

    t->status = trade_status(trade->status);

    if (t->p_long.id != NULL) {
      position_pricing(w_ctx, t, &t->p_long, false);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, &t->p_long);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
      }
    }

    if (t->p_short.id != NULL) {
      position_pricing(w_ctx, t, &t->p_short, false);

      if (verbose) {
        char *restrict const p_info = position_string(w_ctx, t, &t->p_short);

        wout("%s: %s: %s\n", String_chars(w_ctx->e->nm),
             String_chars(w_ctx->m->nm), p_info);

        heap_free(p_info);
      }
    }

    Array_add_tail(trades, t);
  }

  db_trades_close(w_ctx->db);

  items = Array_items(trades);
  for (size_t i = Array_size(trades); i-- > 0;) {
    struct Trade *restrict const t = items[i];
    trade_state_load(w_ctx->db, t);
    Numeric_copy_to(Numeric_0, t->p_long.pnanos);
    Numeric_copy_to(Numeric_0, t->p_short.pnanos);
    if (w_ctx->m_cnf != NULL)
      trade_create(w_ctx, t, samples, sample);
  }

  return trades;
}

static int market_order_func(void *restrict const arg) {
  struct worker_ctx *restrict const w_ctx = arg;
  struct thread_group *restrict const threads = w_ctx->threads;

  w_ctx->db = db_connect(w_ctx->db_name);

  do {
    struct Trade *restrict t = NULL;
    struct Position *restrict p = NULL;
    struct Array *restrict trades = NULL;
    struct Array *restrict samples = NULL;
    size_t i;
    void *const *restrict items;

    Queue_lock(w_ctx->market_queue);

    struct Order *restrict const order =
        Queue_dequeue_await(w_ctx->market_queue);

    if (order == NULL) {
      if (Queue_dequeue_timedout(w_ctx->market_queue) &&
          Queue_size(w_ctx->market_queue) > 0) {
        // exchange_order_func may have enqueued during await
        Queue_unlock(w_ctx->market_queue);
        continue;
      }

      w_ctx->running = false;
      Queue_stop(w_ctx->market_queue);
      break;
    }

    Queue_unlock(w_ctx->market_queue);

    w_ctx->m_cnf = marketconfig(w_ctx->e->nm, w_ctx->m->nm);

    Map_lock(market_samples);
    samples = Map_get(market_samples, order->m_id);
    Map_unlock(market_samples);

    if (samples == NULL) {
      Order_delete(order);
      continue;
    }

    Array_lock(samples);

    if (Array_size(samples) < 2) {
      Array_unlock(samples);
      Order_delete(order);
      continue;
    }

    Map_lock(market_trades);
    trades = Map_get(market_trades, order->m_id);
    Map_unlock(market_trades);

    if (trades == NULL) {
      Array_unlock(samples);
      Order_delete(order);
      continue;
    }

    Array_unlock(samples);

    Array_lock(trades);
    items = Array_items(trades);
    for (i = Array_size(trades); i-- > 0;) {
      struct Trade *restrict const trade = items[i];

      if (trade->p_long.id != NULL &&
          String_equals(trade->p_long.id, order->id)) {
        t = trade;
        p = &trade->p_long;
        break;
      }
      if (trade->p_short.id != NULL &&
          String_equals(trade->p_short.id, order->id)) {
        t = trade;
        p = &trade->p_short;
        break;
      }
    }

    if (t == NULL) {
      Array_unlock(trades);
      Order_delete(order);
      continue;
    }

    if (w_ctx->m_cnf != NULL) {
      if (t->status == TRADE_STATUS_BUYING ||
          t->status == TRADE_STATUS_SELLING) {
        t->a = algorithm_nm(w_ctx->m_cnf->a_nm);
        Array_lock(samples);
        if (Array_size(samples) > 1) {
          const struct Sample *restrict const s = Array_tail(samples);
          mutex_lock(&t->mtx);
          trade_pricing(w_ctx, t, samples, s);
          if (TRADE_IS_READY(t)) {
            position_maintain(w_ctx, t, p, samples, s, order);
            trade_maintain(w_ctx, t, samples, s);
          }
          mutex_unlock(&t->mtx);
        }
        Array_unlock(samples);
      }

      if (t->status == TRADE_STATUS_CANCELLED ||
          t->status == TRADE_STATUS_DONE) {
        mutex_lock(&t->mtx);

        if (!(TRADE_IS_ENQUEUED(t) || TRADE_IS_DELETED(t))) {
          mutex_unlock(&t->mtx);
          trade_delete(t);
        } else {
          TRADE_SET_DELETED(t);
          mutex_unlock(&t->mtx);
        }

        Array_remove_idx(trades, i);
      }
    } else {
      wout("%s: %s: Position: No configuration: %s\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(t->id));

      mutex_lock(&t->mtx);

      if (!(TRADE_IS_ENQUEUED(t) || TRADE_IS_DELETED(t))) {
        mutex_unlock(&t->mtx);
        trade_delete(t);
      } else {
        TRADE_SET_DELETED(t);
        mutex_unlock(&t->mtx);
      }

      Array_remove_idx(trades, i);
    }

    Array_unlock(trades);
    Order_delete(order);
  } while (!terminated);

  db_disconnect(w_ctx->db);

  if (!w_ctx->running)
    Queue_unlock(w_ctx->market_queue);

  thread_group_end_thread(threads);
  thread_exit(EXIT_SUCCESS);
}

static int market_sample_func(void *restrict const arg) {
  void *const *restrict items;
  struct Numeric *restrict const q_return = Numeric_new();
  struct Numeric *restrict const nanos = Numeric_new();
  struct Numeric *restrict const outdated_ns = Numeric_new();
  struct worker_ctx *restrict const w_ctx = arg;
  struct thread_group *restrict const threads = w_ctx->threads;

  w_ctx->db = db_connect(w_ctx->db_name);

  do {
    bool market_ready = true;

    Queue_lock(w_ctx->market_queue);

    struct Sample *restrict const sample =
        Queue_dequeue_await(w_ctx->market_queue);

    if (sample == NULL) {
      if (Queue_dequeue_timedout(w_ctx->market_queue) &&
          Queue_size(w_ctx->market_queue) > 0) {
        // exchange_sample_func may have enqueued during await
        Queue_unlock(w_ctx->market_queue);
        continue;
      }

      w_ctx->running = false;
      Queue_stop(w_ctx->market_queue);
      break;
    }

    Queue_unlock(w_ctx->market_queue);

    w_ctx->m_cnf = marketconfig(w_ctx->e->nm, w_ctx->m->nm);

    bool samples_init = false;
    Map_lock(market_samples);
    struct Array *restrict samples = Map_get(market_samples, w_ctx->m->id);
    if (samples == NULL) {
      samples = Array_new(524288);
      samples_init = true;
      Map_put(market_samples, w_ctx->m->id, samples);
      Map_optimize(market_samples);
    }
    Map_unlock(market_samples);

    Array_lock(samples);

    if (samples_init)
      samples_load(samples, w_ctx);

    Array_add_tail(samples, sample);

    if (Array_size(samples) < 2 || terminated) {
      Array_unlock(samples);
      continue;
    }

    if (w_ctx->m_cnf != NULL) {
      struct Sample *restrict const oldest = Array_head(samples);
      struct Sample *restrict const youngest = Array_tail(samples);

      Numeric_sub_to(youngest->nanos, oldest->nanos, nanos);
      if (Numeric_cmp(nanos, w_ctx->m_cnf->wnanos) < 0)
        market_ready = false;

      Numeric_sub_to(sample->nanos, w_ctx->m_cnf->wnanos, outdated_ns);

      items = Array_items(samples);
      const size_t s_items = Array_size(samples);
      for (size_t i = 0; i < s_items; i++)
        if (Numeric_cmp(((struct Sample *)items[i])->nanos, outdated_ns) > 0) {
          Array_cut(samples, i, s_items - i, Sample_delete);
          break;
        }

    } else
      Array_cut(samples, 0, 2, Sample_delete);

    Array_unlock(samples);

    Map_lock(market_trades);
    struct Array *restrict trades = Map_get(market_trades, w_ctx->m->id);
    if (trades == NULL) {
      trades = trades_load(w_ctx, samples, sample);
      Map_put(market_trades, w_ctx->m->id, trades);
      Map_optimize(market_trades);
    }
    Map_unlock(market_trades);

    Array_lock(trades);

    bool betting = false;
    const bool has_config = quote_return(q_return, w_ctx);
  again:
    items = Array_items(trades);
    for (size_t i = Array_size(trades); i-- > 0;) {
      struct Trade *restrict const t = items[i];

      if (has_config) {
        t->a = algorithm_nm(w_ctx->m_cnf->a_nm);

        if (t->status == TRADE_STATUS_NEW)
          Numeric_copy_to(q_return, t->q_return);

        Array_lock(samples);
        if (Array_size(samples) > 1) {
          const struct Sample *restrict const s = Array_tail(samples);
          mutex_lock(&t->mtx);
          trade_pricing(w_ctx, t, samples, s);
          if (TRADE_IS_READY(t))
            trade_maintain(w_ctx, t, samples, s);
          mutex_unlock(&t->mtx);
        }
        Array_unlock(samples);

        if (t->status == TRADE_STATUS_CANCELLED ||
            t->status == TRADE_STATUS_DONE) {
          mutex_lock(&t->mtx);

          if (!(TRADE_IS_ENQUEUED(t) || TRADE_IS_DELETED(t))) {
            mutex_unlock(&t->mtx);
            trade_delete(t);
          } else {
            TRADE_SET_DELETED(t);
            mutex_unlock(&t->mtx);
          }

          Array_remove_idx(trades, i);
          goto again;
        } else if (t->status == TRADE_STATUS_NEW) {
          betting = true;
          mutex_lock(&t->mtx);
          Numeric_dec(t->pr_samples);
          mutex_unlock(&t->mtx);
        }
      } else {
        wout("%s: %s: Position: No configuration: %s\n",
             String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
             String_chars(t->id));

        Array_remove_idx(trades, i);
        goto again;
      }
    }

    if (!betting && has_config && market_ready) {
      Array_lock(samples);
      if (Array_size(samples) > 1) {
        struct Trade *restrict const t = trade_new(w_ctx->e->id, w_ctx->m->id);
        trade_create(w_ctx, t, samples, Array_tail(samples));
        Array_add_tail(trades, t);
      }
      Array_unlock(samples);
    }

    Array_unlock(trades);
  } while (!terminated);

  db_disconnect(w_ctx->db);

  if (!w_ctx->running)
    Queue_unlock(w_ctx->market_queue);

  Numeric_delete(q_return);
  Numeric_delete(nanos);
  Numeric_delete(outdated_ns);

  thread_group_end_thread(threads);
  thread_exit(EXIT_SUCCESS);
}

static int market_trade_volatility_func(void *restrict const arg) {
  struct worker_ctx *restrict const w_ctx = arg;
  struct thread_group *restrict const threads = w_ctx->threads;
  struct Numeric *restrict const tp_pc = Numeric_new();
  struct Numeric *restrict const r0 = Numeric_new();
  void *const *restrict items;

  w_ctx->db = db_connect(w_ctx->db_name);

  do {
    Queue_lock(w_ctx->market_queue);

    struct Trade *restrict const t = Queue_dequeue_await(w_ctx->market_queue);

    if (t == NULL) {
      if (Queue_dequeue_timedout(w_ctx->market_queue) &&
          Queue_size(w_ctx->market_queue) > 0) {
        // trade_volatility_func may have enqueued during await
        Queue_unlock(w_ctx->market_queue);
        continue;
      }

      w_ctx->running = false;
      Queue_stop(w_ctx->market_queue);
      break;
    }

    Queue_unlock(w_ctx->market_queue);

    if (!String_equals(t->e_id, w_ctx->e->id))
      panic();

    w_ctx->m_cnf = marketconfig(w_ctx->e->nm, w_ctx->m->nm);

    if (w_ctx->m_cnf == NULL || w_ctx->m_cnf->v_pc != NULL) {
      mutex_lock(&t->mtx);
      if (TRADE_IS_DELETED(t)) {
        mutex_unlock(&t->mtx);
        trade_delete(t);
      } else {
        TRADE_RESET(t);
        mutex_unlock(&t->mtx);
      }
      continue;
    }

    db_volatility_open(w_ctx->db, String_chars(w_ctx->e->id),
                       String_chars(w_ctx->m->id), w_ctx->m_cnf->wnanos);

    if (w_ctx->m_cnf->v_wnanos == NULL) {
      Numeric_copy_to(Numeric_0, tp_pc);

      items = Array_items(volatility_windows);
      for (size_t i = Array_size(volatility_windows); !terminated && i-- > 0;) {
        db_volatility(r0, w_ctx->db, items[i]);

        if (Numeric_cmp(r0, tp_pc) > 0)
          Numeric_copy_to(r0, tp_pc);
      }

      if (terminated) {
        mutex_lock(&t->mtx);
        if (TRADE_IS_DELETED(t)) {
          mutex_unlock(&t->mtx);
          trade_delete(t);
        } else {
          TRADE_RESET(t);
          mutex_unlock(&t->mtx);
        }
        db_volatility_close(w_ctx->db);
        continue;
      }
    } else
      db_volatility(tp_pc, w_ctx->db, w_ctx->m_cnf->v_wnanos);

    db_volatility_close(w_ctx->db);

    if (verbose) {
      char *restrict const fee = Numeric_to_char_unscaled(t->fee_pc);
      char *restrict const v = Numeric_to_char_unscaled(tp_pc);
      const struct Pricing *restrict const pricing =
          w_ctx->e->pricing(w_ctx->m);

      wout("%s: %s: Pricing: name: %s, fee: %s%%, volatility: %s%%\n",
           String_chars(w_ctx->e->nm), String_chars(w_ctx->m->nm),
           String_chars(pricing->nm), fee, v);

      mutex_unlock(pricing->mtx);
      Numeric_char_free(fee);
      Numeric_char_free(v);
    }

    mutex_lock(&t->mtx);
    if (TRADE_IS_DELETED(t)) {
      mutex_unlock(&t->mtx);
      trade_delete(t);
    } else {
      TRADE_SET_READY(t, tp_pc);
      Numeric_div_to(t->tp_pc, Numeric_100, r0);
      Numeric_add_to(r0, Numeric_1, t->tp_pf);
      trade_state_save(w_ctx->db, t);
      mutex_unlock(&t->mtx);
    }
  } while (!terminated);

  db_disconnect(w_ctx->db);

  if (!w_ctx->running)
    Queue_unlock(w_ctx->market_queue);

  Numeric_delete(tp_pc);
  Numeric_delete(r0);

  thread_group_end_thread(threads);
  thread_exit(EXIT_SUCCESS);
}

inline static void ticker_worker_delete(void *restrict const entry) {
  if (entry == NULL)
    return;

  struct worker_ctx *restrict const w_ctx = entry;
  Queue_delete(w_ctx->market_queue, Sample_delete);
  Market_delete(w_ctx->m);
  heap_free(w_ctx);
}

static int exchange_sample_func(void *restrict const arg) {
  thrd_t thrd;
  struct worker_ctx *restrict const e_ctx = arg;
  struct Map *restrict const ticker_workers =
      Map_new(StringMapOps, MARKETS_MAP_CAPACITY);

  e_ctx->threads = thread_group_new();

  if (ticker_exporter)
    e_ctx->db = db_connect(e_ctx->db_name);

  while (!terminated) {
    struct Sample *restrict const sample = e_ctx->e->sample_await();

    if (sample == NULL)
      continue;

    if (ticker_exporter)
      db_sample_create(e_ctx->db, String_chars(e_ctx->e->id),
                       String_chars(sample->m_id), sample->nanos,
                       sample->price);

  again:
    struct worker_ctx *restrict m_ctx = Map_get(ticker_workers, sample->m_id);

    if (m_ctx != NULL) {
      Queue_lock(m_ctx->market_queue);

      if (!m_ctx->running) {
        Map_remove(ticker_workers, sample->m_id);
        Queue_unlock(m_ctx->market_queue);
        ticker_worker_delete(m_ctx);
        m_ctx = NULL;
      }
    }

    if (m_ctx == NULL) {
      struct Market *restrict m = e_ctx->e->market(sample->m_id);

      if (m == NULL) {
        werr("%s: Market: Not available: %s\n", String_chars(e_ctx->e->nm),
             String_chars(sample->m_id));

        Sample_delete(sample);
        continue;
      }

      if (!(m->is_tradeable && m->is_active)) {
        mutex_unlock(m->mtx);
        Sample_delete(sample);
        continue;
      }

      m_ctx = worker_ctx_fork(e_ctx);
      m_ctx->m = Market_copy(m);
      mutex_unlock(m->mtx);
      m = NULL;

      m_ctx->market_queue =
          Queue_new(MARKET_TICKER_QUEUE_CAPACITY, &thread_timeout);

      Queue_start(m_ctx->market_queue);

      const int r =
          snprintf(m_ctx->db_name, sizeof(m_ctx->db_name), "%s-%s-tickers",
                   String_chars(e_ctx->e->nm), String_chars(m_ctx->m->nm));

      if (r < 0 || (size_t)r >= sizeof(m_ctx->db_name))
        panic();

      Map_put(ticker_workers, sample->m_id, m_ctx);
      Queue_lock(m_ctx->market_queue);
      m_ctx->running = true;
      thread_group_begin_thread(e_ctx->threads);
      thread_create(&thrd, market_sample_func, m_ctx);
      thread_detach(thrd);
    }

    Queue_enqueue_await(m_ctx->market_queue, sample);

    if (!terminated) {
      if (!m_ctx->running) {
        // market_sample_func may have stopped during await
        Queue_unlock(m_ctx->market_queue);
        goto again;
      }

      if (Queue_enqueue_timedout(m_ctx->market_queue)) {
        wout("%s: %s: Tickers: Stalled: %zu/%zu %" PRIuMAX "s %" PRIuMAX "ns\n",
             String_chars(e_ctx->e->nm), String_chars(m_ctx->m->nm),
             Queue_size(m_ctx->market_queue),
             Queue_capacity(m_ctx->market_queue),
             (uintmax_t)thread_timeout.tv_sec,
             (uintmax_t)thread_timeout.tv_nsec);

        Queue_unlock(m_ctx->market_queue);
        goto again;
      }
    }

    Queue_unlock(m_ctx->market_queue);
  }

  struct MapIterator *restrict it = MapIterator_new(ticker_workers);
  while (MapIterator_next(it))
    Queue_stop(((struct worker_ctx *)MapIterator_value(it))->market_queue);
  MapIterator_delete(it);

  thread_group_join(e_ctx->threads);
  thread_group_delete(e_ctx->threads);

  if (ticker_exporter)
    db_disconnect(e_ctx->db);

  heap_free(e_ctx);

  Map_delete(ticker_workers, ticker_worker_delete);

  thread_group_end_thread(worker);
  thread_exit(EXIT_SUCCESS);
}

inline static void order_worker_delete(void *restrict const entry) {
  if (entry == NULL)
    return;

  struct worker_ctx *restrict const w_ctx = entry;
  Queue_delete(w_ctx->market_queue, Order_delete);
  Market_delete(w_ctx->m);
  heap_free(w_ctx);
}

static int exchange_order_func(void *restrict const arg) {
  thrd_t thrd;
  struct worker_ctx *restrict const e_ctx = arg;
  struct Map *restrict const order_workers =
      Map_new(StringMapOps, MARKETS_MAP_CAPACITY);

  e_ctx->threads = thread_group_new();

  while (!terminated) {
    struct Order *restrict const order = e_ctx->e->order_await();

    if (order == NULL)
      continue;

  again:
    struct worker_ctx *restrict m_ctx = Map_get(order_workers, order->m_id);

    if (m_ctx != NULL) {
      Queue_lock(m_ctx->market_queue);

      if (!m_ctx->running) {
        Map_remove(order_workers, order->m_id);
        Queue_unlock(m_ctx->market_queue);
        order_worker_delete(m_ctx);
        m_ctx = NULL;
      }
    }

    if (m_ctx == NULL) {
      struct Market *restrict m = e_ctx->e->market(order->m_id);

      if (m == NULL) {
        werr("%s: Market: Not available: %s\n", String_chars(e_ctx->e->nm),
             String_chars(order->m_id));

        Order_delete(order);
        continue;
      }

      m_ctx = worker_ctx_fork(e_ctx);
      m_ctx->m = Market_copy(m);
      mutex_unlock(m->mtx);
      m = NULL;

      m_ctx->market_queue =
          Queue_new(MARKET_ORDER_QUEUE_CAPACITY, &thread_timeout);

      Queue_start(m_ctx->market_queue);

      const int r =
          snprintf(m_ctx->db_name, sizeof(m_ctx->db_name), "%s-%s-orders",
                   String_chars(e_ctx->e->nm), String_chars(m_ctx->m->nm));

      if (r < 0 || (size_t)r >= sizeof(m_ctx->db_name))
        panic();

      Map_put(order_workers, order->m_id, m_ctx);
      Queue_lock(m_ctx->market_queue);
      m_ctx->running = true;
      thread_group_begin_thread(e_ctx->threads);
      thread_create(&thrd, market_order_func, m_ctx);
      thread_detach(thrd);
    }

    Queue_enqueue_await(m_ctx->market_queue, order);

    if (!terminated) {
      if (!m_ctx->running) {
        // market_order_func may have stopped during await
        Queue_unlock(m_ctx->market_queue);
        goto again;
      }

      if (Queue_enqueue_timedout(m_ctx->market_queue)) {
        wout("%s: %s: Orders: Stalled: %zu/%zu %" PRIuMAX "s %" PRIuMAX "ns\n",
             String_chars(e_ctx->e->nm), String_chars(m_ctx->m->nm),
             Queue_size(m_ctx->market_queue),
             Queue_capacity(m_ctx->market_queue),
             (uintmax_t)thread_timeout.tv_sec,
             (uintmax_t)thread_timeout.tv_nsec);

        Queue_unlock(m_ctx->market_queue);
        goto again;
      }
    }

    Queue_unlock(m_ctx->market_queue);
  }

  struct MapIterator *restrict it = MapIterator_new(order_workers);
  while (MapIterator_next(it))
    Queue_stop(((struct worker_ctx *)MapIterator_value(it))->market_queue);
  MapIterator_delete(it);

  thread_group_join(e_ctx->threads);
  thread_group_delete(e_ctx->threads);
  heap_free(e_ctx);

  Map_delete(order_workers, order_worker_delete);

  thread_group_end_thread(worker);
  thread_exit(EXIT_SUCCESS);
}

inline static void
trade_volatility_queue_entry_delete(void *restrict const entry) {
  if (entry == NULL)
    return;

  struct Trade *restrict const t = entry;
  mutex_lock(&t->mtx);
  if (TRADE_IS_DELETED(t)) {
    mutex_unlock(&t->mtx);
    trade_delete(t);
  } else {
    TRADE_RESET(t);
    mutex_unlock(&t->mtx);
  }
}

inline static void trade_volatility_worker_delete(void *restrict const entry) {
  if (entry == NULL)
    return;

  struct worker_ctx *restrict const w_ctx = entry;
  Queue_delete(w_ctx->market_queue, trade_volatility_queue_entry_delete);
  Market_delete(w_ctx->m);
  heap_free(w_ctx);
}

static int trade_volatility_func(void *restrict const arg) {
  thrd_t thrd;
  struct worker_ctx *restrict const v_ctx =
      heap_calloc(1, sizeof(struct worker_ctx));

  struct Map *restrict const trade_workers =
      Map_new(StringMapOps, MARKETS_MAP_CAPACITY);

  v_ctx->threads = thread_group_new();

  while (!terminated) {
    Queue_lock(trade_volatility_queue);

    struct Trade *restrict const trade =
        Queue_dequeue_await(trade_volatility_queue);

    if (trade == NULL) {
      thread_group_lock(v_ctx->threads);
      if (Queue_dequeue_timedout(trade_volatility_queue) &&
          (Queue_size(trade_volatility_queue) > 0 ||
           thread_group_thread_count(v_ctx->threads) > 0)) {
        // trade_volatility_enqueue may have enqueued during await
        thread_group_unlock(v_ctx->threads);
        Queue_unlock(trade_volatility_queue);
        continue;
      }

      thread_group_unlock(v_ctx->threads);
      trade_volatility_queue_dequeueing = false;
      Queue_stop(trade_volatility_queue);
      break;
    }

    Queue_unlock(trade_volatility_queue);

  again:
    struct worker_ctx *restrict m_ctx = Map_get(trade_workers, trade->m_id);

    if (m_ctx != NULL) {
      Queue_lock(m_ctx->market_queue);

      if (!m_ctx->running) {
        Map_remove(trade_workers, trade->m_id);
        Queue_unlock(m_ctx->market_queue);
        trade_volatility_worker_delete(m_ctx);
        m_ctx = NULL;
      }
    }

    if (m_ctx == NULL) {
      const struct Exchange *restrict const e = exchange_id(trade->e_id);

      if (e == NULL)
        panic();

      struct Market *restrict m = e->market(trade->m_id);

      if (m == NULL) {
        werr("%s: Market: Not available: %s\n", String_chars(e->nm),
             String_chars(trade->m_id));

        mutex_lock(&trade->mtx);
        if (TRADE_IS_DELETED(trade)) {
          mutex_unlock(&trade->mtx);
          trade_delete(trade);
        } else {
          TRADE_RESET(trade);
          mutex_unlock(&trade->mtx);
        }
        continue;
      }

      m_ctx = worker_ctx_fork(v_ctx);
      m_ctx->e = e;
      m_ctx->m = Market_copy(m);
      mutex_unlock(m->mtx);
      m = NULL;

      m_ctx->market_queue =
          Queue_new(MARKET_TRADE_QUEUE_CAPACITY, &thread_timeout);

      Queue_start(m_ctx->market_queue);

      const int r =
          snprintf(m_ctx->db_name, sizeof(m_ctx->db_name), "%s-%s-positions",
                   String_chars(m_ctx->e->nm), String_chars(m_ctx->m->nm));

      if (r < 0 || (size_t)r >= sizeof(m_ctx->db_name))
        panic();

      Map_put(trade_workers, trade->m_id, m_ctx);
      Queue_lock(m_ctx->market_queue);
      m_ctx->running = true;
      thread_group_begin_thread(v_ctx->threads);
      thread_create(&thrd, market_trade_volatility_func, m_ctx);
      thread_detach(thrd);
    }

    Queue_enqueue_await(m_ctx->market_queue, trade);

    if (!terminated) {
      if (!m_ctx->running) {
        // market_trade_volatility_func may have stopped during await
        Queue_unlock(m_ctx->market_queue);
        goto again;
      }

      if (Queue_enqueue_timedout(m_ctx->market_queue)) {
        wout("%s: %s: Position: Stalled: %s %zu/%zu %" PRIuMAX "s %" PRIuMAX
             "ns\n",
             String_chars(m_ctx->e->nm), String_chars(m_ctx->m->nm),
             String_chars(trade->id), Queue_size(m_ctx->market_queue),
             Queue_capacity(m_ctx->market_queue),
             (uintmax_t)thread_timeout.tv_sec,
             (uintmax_t)thread_timeout.tv_nsec);

        Queue_unlock(m_ctx->market_queue);
        goto again;
      }
    }

    Queue_unlock(m_ctx->market_queue);
  }

  struct MapIterator *restrict it = MapIterator_new(trade_workers);
  while (MapIterator_next(it))
    Queue_stop(((struct worker_ctx *)MapIterator_value(it))->market_queue);
  MapIterator_delete(it);

  thread_group_join(v_ctx->threads);
  thread_group_delete(v_ctx->threads);
  heap_free(v_ctx);

  Map_delete(trade_workers, trade_volatility_worker_delete);

  if (!trade_volatility_queue_dequeueing)
    Queue_unlock(trade_volatility_queue);

  thread_group_end_thread(worker);
  thread_exit(EXIT_SUCCESS);
}

static void trade_volatility_enqueue(const struct Exchange *restrict const e,
                                     const struct Market *restrict const m,
                                     struct Trade *restrict const t) {
  thrd_t thrd;

  Queue_lock(trade_volatility_queue);

again:
  if (!terminated) {
    if (!trade_volatility_queue_dequeueing) {
      trade_volatility_queue_dequeueing = true;
      Queue_start(trade_volatility_queue);
      thread_group_begin_thread(worker);
      thread_create(&thrd, trade_volatility_func, NULL);
      thread_detach(thrd);
    }

    Queue_enqueue_await(trade_volatility_queue, t);

    if (!trade_volatility_queue_dequeueing) {
      // trade_volatility_func may have stopped during await
      goto again;
    }

    if (Queue_enqueue_timedout(trade_volatility_queue)) {
      wout("%s: %s: Position: Stalled: %s %zu/%zu %" PRIuMAX "s %" PRIuMAX
           "ns\n",
           String_chars(e->nm), String_chars(m->nm), String_chars(t->id),
           Queue_size(trade_volatility_queue),
           Queue_capacity(trade_volatility_queue),
           (uintmax_t)thread_timeout.tv_sec, (uintmax_t)thread_timeout.tv_nsec);

      goto again;
    }
  }

  Queue_unlock(trade_volatility_queue);
}

static int stop_func(void *restrict const arg) {
  void *const *restrict items;
  struct timespec sleep_rate = {
      .tv_sec = 15,
      .tv_nsec = 0L,
  };

  while (!terminated)
    thread_sleep(&sleep_rate);

  items = Array_items(exchanges);
  for (size_t i = Array_size(exchanges); i-- > 0;)
    ((struct Exchange *)items[i])->stop();

  Queue_stop(trade_volatility_queue);

  thread_group_end_thread(worker);
  thread_exit(EXIT_SUCCESS);
}

static inline void sample_array_delete(void *restrict const entry) {
  Array_delete(entry, Sample_delete);
}

static inline void trade_array_entry_delete(void *restrict const entry) {
  struct Trade *restrict const t = entry;
  if (t != NULL && !TRADE_IS_ENQUEUED(t))
    trade_delete(t);
}

static inline void trade_array_delete(void *restrict const entry) {
  Array_delete(entry, trade_array_entry_delete);
}

int abagnale(int argc, char *argv[]) {
  thrd_t thrd;
  void *const *restrict items;

  if (Array_size(exchanges) == 0) {
    werr("%s: No exchanges configured\n", String_chars(app_nm));
    return (EXIT_FAILURE);
  }

  ninety_percent_factor = Numeric_from_char("0.9");
  if (ninety_percent_factor == NULL)
    panic();

  market_samples = Map_new(StringMapOps, 0);
  market_trades = Map_new(StringMapOps, 0);

  tls_create(&abag_tls_key, abag_tls_dtor);

  worker = thread_group_new();

  trade_volatility_queue = Queue_new(MARKETS_QUEUE_CAPACITY, &thread_timeout);
  trade_volatility_queue_dequeueing = false;

  items = Array_items(exchanges);
  for (size_t i = Array_size(exchanges); i-- > 0 && !terminated;) {
    struct Exchange *restrict const e = items[i];
    struct worker_ctx *restrict const o_ctx =
        heap_calloc(1, sizeof(struct worker_ctx));

    o_ctx->e = e;
    o_ctx->e->start();

    struct worker_ctx *restrict const s_ctx = worker_ctx_fork(o_ctx);

    const int r = snprintf(s_ctx->db_name, sizeof(s_ctx->db_name), "%s-tickers",
                           String_chars(s_ctx->e->nm));

    if (r < 0 || (size_t)r >= sizeof(s_ctx->db_name))
      panic();

    thread_group_begin_thread(worker);
    thread_create(&thrd, exchange_order_func, o_ctx);
    thread_detach(thrd);

    thread_group_begin_thread(worker);
    thread_create(&thrd, exchange_sample_func, s_ctx);
    thread_detach(thrd);
  }

  thread_group_begin_thread(worker);
  thread_create(&thrd, stop_func, NULL);
  thread_detach(thrd);

  thread_group_join(worker);
  thread_group_delete(worker);

  void *restrict const state_db = db_connect(String_chars(app_nm));
  struct MapIterator *restrict const it = MapIterator_new(market_trades);
  while (MapIterator_next(it)) {
    const struct Array *restrict const trades = MapIterator_value(it);
    items = Array_items(trades);
    for (size_t i = Array_size(trades); i-- > 0;)
      trade_state_save(state_db, items[i]);
  }
  MapIterator_delete(it);
  db_disconnect(state_db);

  Numeric_delete(ninety_percent_factor);

  Map_delete(market_samples, sample_array_delete);
  Map_delete(market_trades, trade_array_delete);
  Queue_delete(trade_volatility_queue, trade_delete);
  tls_delete(abag_tls_key);

  return EXIT_SUCCESS;
}
