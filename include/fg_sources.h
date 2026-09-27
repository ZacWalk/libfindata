/* fg_sources.h - the sources libfindata reads itself: FRED's observations, and the CFTC's and FINRA's positioning
   files.
   SPDX-License-Identifier: MIT

   Acquisition alone: no environment, file, storage or analysis, and no window of dates guessed from a clock. Network
   calls go through the client, whose transport follows no redirect and keeps no cookie. A callback's record and its
   views are valid until it returns - copy what is kept - and a status other than DD_OK from it stops the call at once,
   which returns it with the callback's error; earlier callbacks are not undone. A provider's or transport's failure
   never puts a response body, a URL or a credential in its words. Every dd_string honours its length, and URL inputs
   refuse control bytes. Each call's working memory - its URLs, each page or file and the parse - lives in scratch,
   which is restored before it returns. */

#ifndef FG_SOURCES_H
#define FG_SOURCES_H

#include "fg_data.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- FRED --------------------------------------------------------------------------------------------------- */

typedef enum fg_fred_vintage
{
	FG_FRED_FIRST_RELEASE = 0,
	FG_FRED_LATEST = 1
} fg_fred_vintage;

typedef struct fg_fred_options
{
	dd_string series_id;
	dd_string api_key;
	dd_string observation_start; /* optional YYYY-MM-DD */
	dd_string observation_end;   /* optional YYYY-MM-DD */
	fg_fred_vintage vintage;
} fg_fred_options;

typedef struct fg_fred_observation
{
	dd_string series_id;
	dd_string value_text; /* the exact decimal */
	int64_t observation_date;
	int64_t realtime_start;
	int64_t realtime_end;
	int64_t knowledge_time; /* with has_knowledge_time */
	double value;           /* approximate: value_text is exact */
	bool has_value;         /* FRED's "." is missing, not zero */
	bool is_first_release;
	/* Only FIRST_RELEASE says when a value was published: LATEST's realtime_start is the provider's real-time query
	   window, not an original release date. */
	bool has_knowledge_time;
} fg_fred_observation;

typedef dd_status (*fg_fred_callback)(void* user, const fg_fred_observation* observation, dd_error* error);

/* Every observation of options->series_id through callback, in strictly increasing date order. FIRST_RELEASE asks
   for output_type 4 over ALFRED's whole window and never falls back to revised values; LATEST is asked for explicitly
   and is no original release for a backtest. Pages hold at most 100000 observations, and at most 5000 are followed
   (DD_LIMIT); a page with a missing or mismatched output_type, inconsistent pagination metadata, or an observation
   outside the window or out of order fails (DD_MALFORMED). */
dd_status fg_fred_observations(fg_client* client, const fg_fred_options* options, dd_arena* scratch,
                               fg_fred_callback callback, void* user, dd_error* error);

/* ---- Positioning -------------------------------------------------------------------------------------------- */

typedef enum fg_delimiter
{
	FG_DELIMITER_COMMA = 0, /* RFC 4180 CSV */
	FG_DELIMITER_TAB = 1    /* tab-separated, its fields optionally quoted as CSV's are */
} fg_delimiter;

typedef struct fg_positioning_options
{
	fg_delimiter delimiter;
	dd_string known_date_column; /* optional: the exact header of a column of YYYY-MM-DD dates */
	dd_string market_contains;   /* CFTC alone: a market's name must contain it; empty takes every market */
	int64_t known_at;            /* with has_known_at: when the snapshot was taken, for a row without a known date */
	bool has_known_at;
} fg_positioning_options;

/* The participant fields of fg_cftc_record, as bits of its present. */
typedef enum fg_cftc_field
{
	FG_CFTC_DEALER_LONG = 1,
	FG_CFTC_DEALER_SHORT = 2,
	FG_CFTC_ASSET_MGR_LONG = 4,
	FG_CFTC_ASSET_MGR_SHORT = 8,
	FG_CFTC_LEV_MONEY_LONG = 16,
	FG_CFTC_LEV_MONEY_SHORT = 32
} fg_cftc_field;

typedef struct fg_cftc_record
{
	dd_string market;
	int64_t report_date;
	int64_t knowledge_time; /* with has_knowledge_time */
	uint64_t open_interest;
	uint64_t dealer_long;
	uint64_t dealer_short;
	uint64_t asset_mgr_long;
	uint64_t asset_mgr_short;
	uint64_t lev_money_long;
	uint64_t lev_money_short;
	/* The fg_cftc_field bits of the participant fields read: a missing column or an empty cell leaves its bit clear, never
	   an invented zero position. */
	uint32_t present;
	bool has_knowledge_time;
} fg_cftc_record;

typedef struct fg_finra_record
{
	dd_string debit_text;   /* the field as written, thousands separators and all */
	int64_t month_date;     /* the month's first day, midnight UTC */
	int64_t knowledge_time; /* with has_knowledge_time */
	double debit_balances;  /* USD millions, approximate; with has_debit_balances */
	bool has_knowledge_time;
	bool has_debit_balances;
} fg_finra_record;

typedef dd_status (*fg_cftc_callback)(void* user, const fg_cftc_record* record, dd_error* error);
typedef dd_status (*fg_finra_callback)(void* user, const fg_finra_record* record, dd_error* error);

/* The CFTC's Traders in Financial Futures (futures only) and FINRA's normalized margin statistics, by named columns.
   The CFTC's are named as in its own files, or as its public reporting service (publicreporting.cftc.gov) names them in
   lower case, where a report date may end in a midnight, T00:00:00.000. FINRA requires month (YYYY-MM or YYYY-MM-01) and debit_balances (USD millions); "Debit balances" and "Debit balances
   in millions" are also accepted. These FINRA names are ASCII case-insensitive; missing or ambiguous columns fail.
   Grouped numbers are read by the grammar of fg_s_grouped_count and fg_s_grouped_decimal (fg_source_utils.h), so a leading
   zero other than a lone 0 is malformed. A bad required field fails (DD_MALFORMED) and a blank FINRA balance is missing.
   No lag of three days or a month is guessed: supply a known-date column or a snapshot time. A known time earlier than the
   report or month fails. Rows keep their order. HTML and ZIP input are refused. options may be null: comma-separated, every
   market, no known time. A tab-separated file is converted to CSV in scratch first. */
dd_status fg_cftc_parse(dd_string text, const fg_positioning_options* options, dd_arena* scratch,
                        fg_cftc_callback callback, void* user, dd_error* error);
dd_status fg_finra_parse(dd_string text, const fg_positioning_options* options, dd_arena* scratch,
                         fg_finra_callback callback, void* user, dd_error* error);

/* As the parses, of the body of a public https URL - no credentials or redirects - in scratch. The body must be the
   uncompressed CSV or TSV above, not ZIP, XLSX or HTML: a member of the CFTC's historical ZIP files is passed to the
   parse once the caller has extracted it. No archive is fetched and no report page is scraped. */
dd_status fg_cftc_fetch(fg_client* client, dd_string url, const fg_positioning_options* options, dd_arena* scratch,
                        fg_cftc_callback callback, void* user, dd_error* error);
dd_status fg_finra_fetch(fg_client* client, dd_string url, const fg_positioning_options* options, dd_arena* scratch,
                         fg_finra_callback callback, void* user, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
