/* fg_sec.h - SEC EDGAR: tickers, submissions and filings, archive documents, companyfacts, and the two conversions of a
   filing's HTML - to Markdown, and its inline XBRL facts to JSON.
   SPDX-License-Identifier: MIT

   Every network call goes through fg_sec_get: the client's User-Agent and SEC's pacing. CIKs are positive and at most
   ten decimal digits. A JSON null in an optional member reads as absent, as a missing member does; a required member
   that is null or of the wrong kind fails. A call that returns a tree builds it in arena, and holds the response in
   scratch only until it returns; arena and scratch must differ. On failure *out is untouched. */

#ifndef FG_SEC_H
#define FG_SEC_H

#include "fg_data.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* company_tickers.json: an object of {cik_str, ticker, title} rows, each checked. */
dd_status fg_sec_tickers(fg_client* client, dd_arena* arena, dd_arena* scratch, fg_json** out, dd_error* error);

/* The CIK of ticker in the tree fg_sec_tickers made, ASCII letters without case: an exact match first, then one that
   differs only between the share-class separators . / and -. DD_NOT_FOUND when there is none. */
dd_status fg_sec_ticker_cik(const fg_json* tickers, dd_string ticker, uint64_t* out, dd_error* error);

/* The submissions JSON of cik, its recent filings' arrays checked to agree. */
dd_status fg_sec_submissions(fg_client* client, uint64_t cik, dd_arena* arena, dd_arena* scratch, fg_json** out,
                             dd_error* error);

/* One filing as fg_sec_filings gives it: views valid until the callback returns. */
typedef struct fg_sec_filing
{
	uint64_t cik;
	dd_string accession;
	dd_string form;
	dd_string filing_date;
	dd_string primary_document;
	dd_string report_date;         /* empty when absent or null */
	dd_string acceptance_datetime; /* empty when absent or null */
} fg_sec_filing;

typedef dd_status (*fg_sec_filing_callback)(void* user, const fg_sec_filing* filing, dd_error* error);

typedef struct fg_sec_filings_options
{
	dd_string since;        /* inclusive YYYY-MM-DD; empty: 2022-01-01 */
	const dd_string* forms; /* null: 10-K and 10-Q; with form_count 0 and not null: every form */
	size_t form_count;
	bool recent_only; /* false: the older submissions files that reach since are followed too */
} fg_sec_filings_options;

/* Each of cik's filings since options->since of the forms asked for, through callback, recent ones first and then the
   older pages', each accession once. A failure - HTTP, parse or the callback's - stops at once; earlier callbacks are
   not undone. A filing outside the forms or the date is skipped before its document path is checked; an included
   one's nonempty primary_document follows fg_sec_filing_fetch's rules, and an empty one is skipped. The submissions,
   the pages and the record of accessions seen live in scratch until the call returns. */
dd_status fg_sec_filings(fg_client* client, uint64_t cik, const fg_sec_filings_options* options, dd_arena* scratch,
                         fg_sec_filing_callback callback, void* user, dd_error* error);

/* https://www.sec.gov/Archives/edgar/data/<cik>/<accession>/<document>, its body into arena and its view into *out.
   accession is NNNNNNNNNN-NN-NNNNNN; document a relative path of at most 255 bytes of slash-separated components of
   ASCII letters, digits, _ . and -, none empty, "." or "..", so the path stays within the accession: no leading slash,
   backslash, URL, percent escape, query or fragment (DD_INVALID_ARGUMENT). */
dd_status fg_sec_filing_fetch(fg_client* client, uint64_t cik, dd_string accession, dd_string document, dd_arena* arena,
                              dd_string* out, dd_error* error);

/* The companyfacts JSON of cik, its CIK, entity name and facts object checked. */
dd_status fg_sec_companyfacts(fg_client* client, uint64_t cik, dd_arena* arena, dd_arena* scratch, fg_json** out,
                              dd_error* error);

/* One fact as fg_sec_companyfacts_extract gives it: views into the tree, valid as long as it is. */
typedef struct fg_sec_companyfact
{
	uint64_t cik;
	dd_string entity_name;
	dd_string taxonomy;
	dd_string name;
	dd_string label;
	dd_string description;
	dd_string unit;
	dd_string start;
	dd_string end;
	dd_string filed;
	dd_string accession;
	dd_string form;
	dd_string fiscal_period;
	dd_string frame;
	const fg_json* value;       /* a number - its text exact - or a string */
	const fg_json* fiscal_year; /* an optional JSON number, unconverted */
	int64_t period_start;       /* UTC Unix seconds; 0 for an instant */
	int64_t period_end;
	int64_t knowledge_time; /* always the filed date, never the period's end */
	bool has_start;         /* an instant has no start */
} fg_sec_companyfact;

typedef dd_status (*fg_sec_companyfact_callback)(void* user, const fg_sec_companyfact* fact, dd_error* error);

/* Every fact of a companyfacts tree - every taxonomy, tag, unit and vintage - through callback: extraction alone, no
   catalogue, cadence or storage. Invalid dates and shapes fail rather than drop facts quietly; earlier callbacks are not
   undone on a later failure. */
dd_status fg_sec_companyfacts_extract(const fg_json* tree, fg_sec_companyfact_callback callback, void* user,
                                      dd_error* error);

/* A filing's HTML as Markdown, appended to out: metadata and hidden content dropped; structure, headings and padded
   tables kept; Unicode entities decoded; SEC's cover, headings and footers recognised (a cover is dropped only when a
   PART or table-of-contents line ends it); whitespace normalised. Inline XBRL values stay visible, its metadata does
   not; links keep their text, images go, tables nested in cells flatten. Comments and colspan are read as browsers read
   them: "<!-->" and "<!--->" are empty comments and "--!>" also ends one; an invalid or zero colspan is 1 and a larger
   one is clamped to 1000; a row spans at most 1024 columns (DD_LIMIT). html must be UTF-8 without NUL. The passes'
   buffers live in scratch, which out must not grow in, until the call returns; on failure out keeps its length. */
dd_status fg_html_to_markdown(dd_string html, dd_arena* scratch, dd_memory_file* out, dd_error* error);

/* A filing's inline XBRL facts, distinct from companyfacts: a JSON array in arena of objects with name, context, unit,
   decimals, scale, sign, format, text, numeric, nil and value, and the start, end or instant dates and period_start and
   period_end where the context has them. Numbers keep their exact decimal text, scaled by exponent, never through a
   double; decimals is precision, not rounding; scale, precision and the combined exponent are limited to 100000.
   Numeric transforms are resolved by their in-scope XML namespace and local name; only the implemented XBRL registry
   transforms are applied. Unsupported or unbound formats, nil facts, and unformatted dashes or N/A give value null.
   Empty numeric text gives null except with fixed-zero. Malformed numeric text fails. A sign of '-' negates a value
   once: a minus, parentheses or U+2212 already in plain text leave it negative, and a zero is never negative. A context
   without a definition keeps its id alone. Continuations and ix:exclude are followed; a cycle or a missing link fails. No
   filing date is inferred: join with the submissions for when a fact was known. Contexts and continuations are indexed in
   scratch. */
dd_status fg_xbrl_extract(dd_string html, dd_arena* arena, dd_arena* scratch, fg_json** out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
