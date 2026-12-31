/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Font.
 *
 * Ghoti.io Font is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Font is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * A small regular-expression matcher. See nfa.h.
 */

#include <string.h>
#include "nfa.h"

enum { RE_EMPTY, RE_SET, RE_SEQ, RE_ALT, RE_STAR, RE_REP_COPY };

typedef struct GFNT_ReNode {
  int kind;
  uint64_t set;
  GFNT_Re a;
  GFNT_Re b;
} GFNT_ReNode;

struct GFNT_Nfa {
  // States are numbered; a state has up to two outgoing transitions: an epsilon
  // pair, or one labelled by a set.
  size_t count;
  uint64_t * label;   // 0 for an epsilon state
  int * next1;        // the labelled target, or the first epsilon target; -1
  int * next2;        // the second epsilon target; -1
  int * accept;       // the token a final state accepts, or -1
  int start;
  size_t words;       // uint64_t words in a state set
  const GFNT_Allocator * allocator;
};

void gfnt_re_init(GFNT_ReBuilder * b, const GFNT_Allocator * allocator) {
  memset(b, 0, sizeof *b);
  b->allocator = allocator;
}

void gfnt_re_free(GFNT_ReBuilder * b) {
  b->allocator->free_fn(b->allocator->ctx, b->nodes);
  memset(b, 0, sizeof *b);
}

static GFNT_Re gfnt_re_add(GFNT_ReBuilder * b, int kind, uint64_t set,
    GFNT_Re a, GFNT_Re c) {
  GFNT_ReNode * node;

  if (b->oom) {
    return 0;
  }
  if (b->count == b->capacity) {
    size_t wanted = b->capacity ? b->capacity * 2 : 64;
    GFNT_ReNode * grown = b->allocator->realloc_fn(b->allocator->ctx, b->nodes,
        wanted * sizeof *b->nodes);

    if (!grown) {
      b->oom = true;
      return 0;
    }
    b->nodes = grown;
    b->capacity = wanted;
  }
  node = &b->nodes[b->count];
  node->kind = kind;
  node->set = set;
  node->a = a;
  node->b = c;
  return (GFNT_Re)b->count++;
}

GFNT_Re gfnt_re_empty(GFNT_ReBuilder * b) {
  return gfnt_re_add(b, RE_EMPTY, 0, 0, 0);
}

GFNT_Re gfnt_re_set(GFNT_ReBuilder * b, uint64_t set) {
  return gfnt_re_add(b, RE_SET, set, 0, 0);
}

GFNT_Re gfnt_re_sym(GFNT_ReBuilder * b, unsigned category) {
  return gfnt_re_set(b, (uint64_t)1 << category);
}

GFNT_Re gfnt_re_seq(GFNT_ReBuilder * b, GFNT_Re a, GFNT_Re c) {
  return gfnt_re_add(b, RE_SEQ, 0, a, c);
}

GFNT_Re gfnt_re_alt(GFNT_ReBuilder * b, GFNT_Re a, GFNT_Re c) {
  return gfnt_re_add(b, RE_ALT, 0, a, c);
}

GFNT_Re gfnt_re_star(GFNT_ReBuilder * b, GFNT_Re a) {
  return gfnt_re_add(b, RE_STAR, 0, a, 0);
}

GFNT_Re gfnt_re_plus(GFNT_ReBuilder * b, GFNT_Re a) {
  return gfnt_re_seq(b, a, gfnt_re_star(b, a));
}

GFNT_Re gfnt_re_opt(GFNT_ReBuilder * b, GFNT_Re a) {
  return gfnt_re_alt(b, a, gfnt_re_empty(b));
}

GFNT_Re gfnt_re_rep(GFNT_ReBuilder * b, GFNT_Re a, unsigned min,
    unsigned max) {
  GFNT_Re result = gfnt_re_empty(b);
  unsigned i;

  for (i = 0; i < min; i++) {
    result = gfnt_re_seq(b, result, a);
  }
  if (max > min) {
    // The optional ones nest, so a repetition costs its length and not its square.
    GFNT_Re tail = gfnt_re_empty(b);

    for (i = min; i < max; i++) {
      tail = gfnt_re_opt(b, gfnt_re_seq(b, a, tail));
    }
    result = gfnt_re_seq(b, result, tail);
  }
  return result;
}

GFNT_Re gfnt_re_seqn(GFNT_ReBuilder * b, size_t n, const GFNT_Re * parts) {
  GFNT_Re result = gfnt_re_empty(b);
  size_t i;

  for (i = 0; i < n; i++) {
    result = gfnt_re_seq(b, result, parts[i]);
  }
  return result;
}

/** A fragment of the automaton under construction: where it starts and ends. */
typedef struct Frag {
  int start;
  int end;
} Frag;

typedef struct Builder {
  GFNT_Nfa * nfa;
  size_t capacity;
  bool oom;
} Builder;

static int nfa_state(Builder * bld, uint64_t label) {
  GFNT_Nfa * n = bld->nfa;

  if (bld->oom) {
    return 0;
  }
  if (n->count == bld->capacity) {
    size_t wanted = bld->capacity ? bld->capacity * 2 : 256;
    uint64_t * l = n->allocator->realloc_fn(n->allocator->ctx, n->label, wanted * sizeof *l);
    int * a;
    int * b;
    int * c;

    if (!l) {
      bld->oom = true;
      return 0;
    }
    n->label = l;
    a = n->allocator->realloc_fn(n->allocator->ctx, n->next1, wanted * sizeof *a);
    if (!a) {
      bld->oom = true;
      return 0;
    }
    n->next1 = a;
    b = n->allocator->realloc_fn(n->allocator->ctx, n->next2, wanted * sizeof *b);
    if (!b) {
      bld->oom = true;
      return 0;
    }
    n->next2 = b;
    c = n->allocator->realloc_fn(n->allocator->ctx, n->accept, wanted * sizeof *c);
    if (!c) {
      bld->oom = true;
      return 0;
    }
    n->accept = c;
    bld->capacity = wanted;
  }
  n->label[n->count] = label;
  n->next1[n->count] = -1;
  n->next2[n->count] = -1;
  n->accept[n->count] = -1;
  return (int)n->count++;
}

/** Add an epsilon edge from @p from to @p to, in a free slot of @p from. */
static void nfa_eps(Builder * bld, int from, int to) {
  GFNT_Nfa * n = bld->nfa;

  if (bld->oom) {
    return;
  }
  if (n->next1[from] < 0) {
    n->next1[from] = to;
  }
  else {
    n->next2[from] = to;
  }
}

static Frag nfa_build(Builder * bld, const GFNT_ReNode * nodes, GFNT_Re re) {
  const GFNT_ReNode * node = &nodes[re];
  Frag f;
  Frag g;
  int s;
  int e;

  switch (node->kind) {
    case RE_EMPTY:
      s = nfa_state(bld, 0);
      f.start = s;
      f.end = s;
      return f;
    case RE_SET:
      s = nfa_state(bld, node->set);
      e = nfa_state(bld, 0);
      if (!bld->oom) {
        bld->nfa->next1[s] = e;
      }
      f.start = s;
      f.end = e;
      return f;
    case RE_SEQ:
      f = nfa_build(bld, nodes, node->a);
      g = nfa_build(bld, nodes, node->b);
      nfa_eps(bld, f.end, g.start);
      f.end = g.end;
      return f;
    case RE_ALT:
      f = nfa_build(bld, nodes, node->a);
      g = nfa_build(bld, nodes, node->b);
      s = nfa_state(bld, 0);
      e = nfa_state(bld, 0);
      nfa_eps(bld, s, f.start);
      nfa_eps(bld, s, g.start);
      nfa_eps(bld, f.end, e);
      nfa_eps(bld, g.end, e);
      f.start = s;
      f.end = e;
      return f;
    case RE_STAR:
      f = nfa_build(bld, nodes, node->a);
      s = nfa_state(bld, 0);
      e = nfa_state(bld, 0);
      nfa_eps(bld, s, f.start);
      nfa_eps(bld, s, e);
      nfa_eps(bld, f.end, f.start);
      nfa_eps(bld, f.end, e);
      f.start = s;
      f.end = e;
      return f;
    default:
      break;
  }
  f.start = 0;
  f.end = 0;
  return f;
}

GFNT_Nfa * gfnt_nfa_compile(const GFNT_ReBuilder * b, const GFNT_Re * roots,
    size_t count) {
  Builder bld;
  GFNT_Nfa * nfa;
  int root_start;
  size_t i;
  int cursor = -1;

  if (b->oom) {
    return NULL;
  }
  nfa = b->allocator->calloc_fn(b->allocator->ctx, 1, sizeof *nfa);
  if (!nfa) {
    return NULL;
  }
  nfa->allocator = b->allocator;
  bld.nfa = nfa;
  bld.capacity = 0;
  bld.oom = false;
  // A chain of epsilon states, one per root, so that the start state reaches each.
  root_start = nfa_state(&bld, 0);
  cursor = root_start;
  for (i = 0; i < count && !bld.oom; i++) {
    Frag f = nfa_build(&bld, b->nodes, roots[i]);
    int split;

    // `cursor` branches to this root and to the next splitter.
    split = nfa_state(&bld, 0);
    nfa_eps(&bld, cursor, f.start);
    nfa_eps(&bld, cursor, split);
    if (!bld.oom) {
      nfa->accept[f.end] = (int)i;
    }
    cursor = split;
  }
  if (bld.oom) {
    gfnt_nfa_free(nfa);
    return NULL;
  }
  nfa->start = root_start;
  nfa->words = (nfa->count + 63) / 64;
  return nfa;
}

void gfnt_nfa_free(GFNT_Nfa * nfa) {
  const GFNT_Allocator * a;

  if (!nfa) {
    return;
  }
  a = nfa->allocator;
  a->free_fn(a->ctx, nfa->label);
  a->free_fn(a->ctx, nfa->next1);
  a->free_fn(a->ctx, nfa->next2);
  a->free_fn(a->ctx, nfa->accept);
  a->free_fn(a->ctx, nfa);
}

/** Add a state and everything reachable from it by epsilon edges to a set. */
static void nfa_closure(const GFNT_Nfa * n, uint64_t * set, int * stack,
    int state) {
  size_t top = 0;

  stack[top++] = state;
  while (top) {
    int s = stack[--top];

    if (set[s >> 6] & ((uint64_t)1 << (s & 63))) {
      continue;
    }
    set[s >> 6] |= (uint64_t)1 << (s & 63);
    if (n->label[s] == 0) {
      if (n->next1[s] >= 0) {
        stack[top++] = n->next1[s];
      }
      if (n->next2[s] >= 0) {
        stack[top++] = n->next2[s];
      }
    }
  }
}

/* --- matching --------------------------------------------------------------- */

#define DFA_UNKNOWN (-1)
#define DFA_DEAD (-2)
#define DFA_CATEGORIES 64

/*
 * The sets of states a run meets, each made the first time it is met: a deterministic
 * automaton of the part of the grammar the text uses.
 *
 * `trail` is what makes a run linear. A scan that passes its last match reads on in the hope
 * of a longer one, and a grammar that begins with a repetition lets it read to the end of
 * the run from every character. Where such a scan went after its last match it leaves the
 * set it was in; a later scan that comes to the same place in the same set would find what
 * that one found, which is nothing, and stops.
 */
struct GFNT_NfaRun {
  const GFNT_Nfa * nfa;
  const GFNT_Allocator * allocator;
  const uint8_t * categories;
  size_t length;
  uint64_t * sets;           // nfa->words for each
  int * accept;              // the token each accepts, or -1
  int * next;                // DFA_CATEGORIES for each
  size_t count;
  size_t capacity;
  int * stack;
  int * trail;               // the set a failed scan was in before each character, plus one
  bool oom;
};

void gfnt_nfa_run_free(GFNT_NfaRun * run) {
  const GFNT_Allocator * a;

  if (!run) {
    return;
  }
  a = run->allocator;
  a->free_fn(a->ctx, run->sets);
  a->free_fn(a->ctx, run->accept);
  a->free_fn(a->ctx, run->next);
  a->free_fn(a->ctx, run->stack);
  a->free_fn(a->ctx, run->trail);
  a->free_fn(a->ctx, run);
}

/** Room for one more set, and that room cleared. */
static bool dfa_reserve(GFNT_NfaRun * run) {
  const GFNT_Allocator * a = run->allocator;
  const size_t w = run->nfa->words;

  if (run->count == run->capacity) {
    const size_t wanted = run->capacity ? run->capacity * 2 : 16;
    uint64_t * sets = a->realloc_fn(a->ctx, run->sets, wanted * w * sizeof *sets);
    int * accept;
    int * next;

    if (!sets) {
      run->oom = true;
      return false;
    }
    run->sets = sets;
    accept = a->realloc_fn(a->ctx, run->accept, wanted * sizeof *accept);
    if (!accept) {
      run->oom = true;
      return false;
    }
    run->accept = accept;
    next = a->realloc_fn(a->ctx, run->next, wanted * DFA_CATEGORIES * sizeof *next);
    if (!next) {
      run->oom = true;
      return false;
    }
    run->next = next;
    run->capacity = wanted;
  }
  memset(&run->sets[run->count * w], 0, w * sizeof *run->sets);
  return true;
}

/** The number of the set built in the room past the last one: an old one if it is not new. */
static int dfa_intern(GFNT_NfaRun * run) {
  const GFNT_Nfa * nfa = run->nfa;
  const size_t w = nfa->words;
  const uint64_t * made = &run->sets[run->count * w];
  bool any = false;
  int accept = -1;
  size_t s;

  for (s = 0; s < w; s++) {
    any = any || made[s];
  }
  if (!any) {
    return DFA_DEAD;
  }
  for (s = 0; s < run->count; s++) {
    if (memcmp(&run->sets[s * w], made, w * sizeof *made) == 0) {
      return (int)s;
    }
  }
  // The first token wins a tie.
  for (s = 0; s < nfa->count; s++) {
    if (((made[s >> 6] >> (s & 63)) & 1) && nfa->accept[s] >= 0
        && (accept < 0 || nfa->accept[s] < accept)) {
      accept = nfa->accept[s];
    }
  }
  run->accept[run->count] = accept;
  for (s = 0; s < DFA_CATEGORIES; s++) {
    run->next[run->count * DFA_CATEGORIES + s] = DFA_UNKNOWN;
  }
  return (int)run->count++;
}

/** The set after @p from on a character of @p category. */
static int dfa_step(GFNT_NfaRun * run, int from, unsigned category) {
  const GFNT_Nfa * nfa = run->nfa;
  const size_t w = nfa->words;
  const size_t slot = (size_t)from * DFA_CATEGORIES + category;
  size_t s;
  int to = run->next[slot];

  if (to != DFA_UNKNOWN) {
    return to;
  }
  if (!dfa_reserve(run)) {
    return DFA_DEAD;
  }
  for (s = 0; s < nfa->count; s++) {
    if (((run->sets[(size_t)from * w + (s >> 6)] >> (s & 63)) & 1) && nfa->label[s]
        && ((nfa->label[s] >> category) & 1) && nfa->next1[s] >= 0) {
      nfa_closure(nfa, &run->sets[run->count * w], run->stack, nfa->next1[s]);
    }
  }
  to = dfa_intern(run);
  run->next[slot] = to;
  return to;
}

GFNT_NfaRun * gfnt_nfa_run_create(const GFNT_Nfa * nfa, const uint8_t * categories,
    size_t length, const GFNT_Allocator * allocator) {
  GFNT_NfaRun * run = allocator->calloc_fn(allocator->ctx, 1, sizeof *run);

  if (!run) {
    return NULL;
  }
  run->nfa = nfa;
  run->allocator = allocator;
  run->categories = categories;
  run->length = length;
  // A state is pushed by an edge, and has two.
  run->stack = allocator->calloc_fn(allocator->ctx, 2 * nfa->count + 1, sizeof *run->stack);
  run->trail = allocator->calloc_fn(allocator->ctx, length + 1, sizeof *run->trail);
  if (!run->stack || !run->trail || !dfa_reserve(run)) {
    gfnt_nfa_run_free(run);
    return NULL;
  }
  nfa_closure(nfa, run->sets, run->stack, nfa->start);
  dfa_intern(run);
  return run;
}

size_t gfnt_nfa_run_match(GFNT_NfaRun * run, size_t start, int * token) {
  size_t best = start;
  int best_token = -1;
  int state = 0;
  size_t pos = start;
  size_t i;

  for (;;) {
    if (pos > start) {
      if (run->accept[state] >= 0) {
        best = pos;
        best_token = run->accept[state];
      }
      else if (run->trail[pos] == state + 1) {
        break;
      }
    }
    if (pos >= run->length) {
      break;
    }
    state = dfa_step(run, state, run->categories[pos]);
    if (state < 0) {
      break;
    }
    pos++;
  }
  // The way past the last match, again, now that it is known to lead to none.
  state = 0;
  for (i = start; i < pos && state >= 0; i++) {
    state = dfa_step(run, state, run->categories[i]);
    if (state >= 0 && i + 1 > best) {
      run->trail[i + 1] = state + 1;
    }
  }
  *token = best_token;
  return best - start;
}

bool gfnt_nfa_run_oom(const GFNT_NfaRun * run) {
  return run->oom;
}
