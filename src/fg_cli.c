/* fg_cli.c - findata_cli's commands: arguments checked, credentials found, a client made, and results written as
   compact JSON, JSON lines or Markdown. Every allocation comes from the caller's allocator: two growing arenas - one
   for results and each record while it is written, one the library works in - and the client's block.
   SPDX-License-Identifier: MIT */

#include "fg_cli.h"

#include "fg_os.h"
#include "fg_sec.h"
#include "fg_sources.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum
{
	MAX_LOCAL_FILE = 256 * 1024 * 1024, /* a local input's limit */
	ENV_LEVELS = 8                      /* the directories --env-dir searches */
};

static const char* const help[] = {"libfindata - acquisition examples in C (no analysis or storage)\n"
                                   "Usage: findata COMMAND [ACTION] OPTIONS\n"
                                   "  findata --help | help\n"
                                   "  findata COMMAND [ACTION] --help\n"
                                   "\n"
                                   "SEC (requires --user-agent TEXT or SEC_USER_AGENT):\n"
                                   "  sec tickers                         JSON ticker map\n"
                                   "  sec map --ticker SYMBOL             JSON {ticker,cik}\n"
                                   "  sec companyfacts --cik CIK           Full provider JSON, all vintages\n"
                                   "  sec filings --cik CIK --since YYYY-MM-DD\n"
                                   "      [--form FORM | --all-forms] [--recent-only]     JSONL\n"
                                   "      Default forms: 10-K and 10-Q; follows older pages by default.\n"
                                   "  sec document --cik CIK --accession NNNNNNNNNN-NN-NNNNNN --document NAME\n"
                                   "      JSON {cik,accession,document,html}; downloads the actual document.\n"
                                   "  sec markdown --cik CIK --accession ACCESSION --document NAME\n"
                                   "      Downloads and converts to Markdown on stdout.\n"
                                   "  sec xbrl --cik CIK --accession ACCESSION --document NAME\n"
                                   "      Downloads and extracts inline XBRL as a JSON array.\n"
                                   "\n"
                                   "FRED (requires --api-key KEY or FRED_API_KEY):\n"
                                   "  fred observations --series ID --start YYYY-MM-DD --end YYYY-MM-DD\n"
                                   "      [--latest]                      JSONL\n"
                                   "      Default: first release (ALFRED output_type=4), NEVER falls back.\n"
                                   "      --latest explicitly selects revised data, not release-time history.\n",
                                   "\n"
                                   "Positioning (explicit uncompressed public HTTPS CSV/TSV or local file):\n"
                                   "  cftc (--url HTTPS-URL | --file PATH) [--delimiter csv|tsv]\n"
                                   "      [--known-date-column NAME] [--known-at SECONDS] [--market-contains TEXT]\n"
                                   "  finra (--url HTTPS-URL | --file PATH) [--delimiter csv|tsv]\n"
                                   "      [--known-date-column NAME] [--known-at SECONDS]\n"
                                   "      JSONL; CSV default. CFTC uses TFF Futures Only named columns;\n"
                                   "      FINRA needs named month and debit_balances columns (USD millions).\n"
                                   "      No inferred publication lag; missing values/knowledge are null.\n",
                                   "\n"
                                   "Local (no client, network, or credentials):\n"
                                   "  convert --file PATH                 HTML to Markdown on stdout\n"
                                   "  xbrl --file PATH                    Inline XBRL JSON array\n"
                                   "\n"
                                   "Network options: [--user-agent TEXT] [--env-dir ABSOLUTE-DIRECTORY]\n"
                                   "  --env-dir explicitly calls fg_os_env_load_upward (up to eight levels).\n"
                                   "  No implicit .env reads. Precedence: flag > process environment > .env.\n"
                                   "  --env-dir / --user-agent are not accepted in local file modes.\n"
                                   "Output: compact sorted-key JSON or one record per line (JSONL), except\n"
                                   "  explicit Markdown commands. Unix timestamps are integer UTC seconds.\n"
                                   "  Integer quantities and decimal lexemes stay exact. FINRA debit_balances\n"
                                   "  are approximate; FINRA also retains debit_text.\n"
                                   "  Streamed records already written are not rolled back on later errors.\n"
                                   "  Local input limit: 256 MiB. Redirect stdout to save output.\n"
                                   "Exit: 0 success; otherwise the dd_status that failed (1 invalid argument,\n"
                                   "  3 malformed, 7 no memory, 8 limit reached, 9 not found, 16 i/o error,\n"
                                   "  17 refused: an HTTP status outside 2xx, 19 timed out). Errors go to stderr\n"
                                   "  and omit provider/transport details to avoid disclosing credentials.\n"
                                   "All options require separate values; duplicates, extra arguments and\n"
                                   "  unrecognized options fail. Help must be used without other options.\n"};

typedef enum cli_option
{
	USER_AGENT,
	ENV_DIR,
	API_KEY,
	CIK,
	TICKER,
	SINCE,
	FORM,
	ALL_FORMS,
	RECENT_ONLY,
	ACCESSION,
	DOCUMENT,
	SERIES,
	START,
	END,
	LATEST,
	KNOWN_AT,
	URL,
	FILE_PATH,
	DELIMITER,
	KNOWN_COLUMN,
	MARKET_CONTAINS,
	OPTION_COUNT
} cli_option;

/* Sets of options, as bits by cli_option. */
enum
{
	NETWORK = (1 << USER_AGENT) | (1 << ENV_DIR),
	DOCUMENT_OPTIONS = (1 << CIK) | (1 << ACCESSION) | (1 << DOCUMENT),
	WINDOW = (1 << START) | (1 << END),
	POSITIONING = (1 << URL) | (1 << FILE_PATH) | (1 << DELIMITER) | (1 << KNOWN_COLUMN) | (1 << KNOWN_AT)
};

static const char* const option_names[OPTION_COUNT] =
	{"--user-agent",     "--env-dir", "--api-key",   "--cik",         "--ticker",
     "--since",          "--form",    "--all-forms", "--recent-only", "--accession",
     "--document",       "--series",  "--start",     "--end",         "--latest",
     "--known-at",       "--url",     "--file",      "--delimiter",   "--known-date-column",
     "--market-contains"};

typedef enum cli_command
{
	SEC_TICKERS,
	SEC_MAP,
	SEC_FACTS,
	SEC_FILINGS,
	SEC_DOCUMENT,
	SEC_MARKDOWN,
	SEC_XBRL,
	FRED,
	CFTC,
	FINRA,
	CONVERT,
	XBRL
} cli_command;

typedef struct command_spec
{
	const char* command;
	const char* action; /* null: none */
	cli_command id;
	uint32_t required;
	uint32_t optional;
} command_spec;

static const command_spec commands[] = {{"sec", "tickers", SEC_TICKERS, 0, NETWORK},
                                        {"sec", "map", SEC_MAP, 1 << TICKER, NETWORK},
                                        {"sec", "companyfacts", SEC_FACTS, 1 << CIK, NETWORK},
                                        {"sec", "filings", SEC_FILINGS, (1 << CIK) | (1 << SINCE),
                                         NETWORK | (1 << FORM) | (1 << ALL_FORMS) | (1 << RECENT_ONLY)},
                                        {"sec", "document", SEC_DOCUMENT, DOCUMENT_OPTIONS, NETWORK},
                                        {"sec", "markdown", SEC_MARKDOWN, DOCUMENT_OPTIONS, NETWORK},
                                        {"sec", "xbrl", SEC_XBRL, DOCUMENT_OPTIONS, NETWORK},
                                        {"fred", "observations", FRED, (1 << SERIES) | WINDOW,
                                         NETWORK | (1 << API_KEY) | (1 << LATEST)},
                                        {"cftc", NULL, CFTC, 0, NETWORK | POSITIONING | (1 << MARKET_CONTAINS)},
                                        {"finra", NULL, FINRA, 0, NETWORK | POSITIONING},
                                        {"convert", NULL, CONVERT, 1 << FILE_PATH, 0},
                                        {"xbrl", NULL, XBRL, 1 << FILE_PATH, 0}};

typedef struct cli_args
{
	const command_spec* spec;
	const char* values[OPTION_COUNT];
	uint32_t seen;
	bool help;
	bool local;
	uint64_t cik;
	int64_t known_at;
} cli_args;

/* One run: what it holds, released by run_close, newest first. */
typedef struct cli_run
{
	const fg_cli_env* env;
	const cli_args* args;
	FILE* out;
	dd_arena arena;   /* results, and each record while it is written */
	dd_arena scratch; /* the library's working memory */
	fg_transport system;
	bool opened; /* system was opened */
	fg_client* client;
} cli_run;

static dd_status fail(dd_error* error, dd_status status, const char* text)
{
	return dd_fail(error, status, dd_string_cstr(text));
}

static uint32_t bit(cli_option option)
{
	return (uint32_t)1 << (uint32_t)option;
}

static dd_string arg(const cli_args* a, cli_option key)
{
	return dd_string_cstr(a->values[key]);
}

static bool has(const cli_args* a, cli_option key)
{
	return (a->seen & bit(key)) != 0;
}

static bool same(const char* a, const char* b)
{
	return strcmp(a, b) == 0;
}

static bool absolute_directory(const char* s)
{
	size_t n = strlen(s);
	if (s[0] == '/')
	{
		return true;
	}
	if (n >= 3 && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':' &&
	    (s[2] == '\\' || s[2] == '/'))
	{
		return true;
	}
	return n >= 3 && s[0] == '\\' && s[1] == '\\' && s[2] != '\\';
}

/* Integer seconds as JSON writes them: an optional '-', and digits without a leading zero. */
static dd_status integer_arg(dd_string text, int64_t* out, dd_error* e)
{
	size_t start = text.len != 0 && text.p[0] == '-' ? 1 : 0;
	bool negative = start == 1;
	uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	uint64_t magnitude = 0;
	size_t i;
	if (start == text.len)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Expected integer seconds");
	}
	for (i = start; i < text.len; ++i)
	{
		if (text.p[i] < '0' || text.p[i] > '9')
		{
			return fail(e, DD_INVALID_ARGUMENT, "Expected integer seconds");
		}
	}
	if (text.p[start] == '0' && text.len - start > 1)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Invalid integer seconds");
	}
	for (i = start; i < text.len; ++i)
	{
		uint64_t digit = (uint64_t)(text.p[i] - '0');
		if (magnitude > (limit - digit) / 10)
		{
			return fail(e, DD_INVALID_ARGUMENT, "Invalid integer seconds");
		}
		magnitude = magnitude * 10 + digit;
	}
	if (!negative)
	{
		*out = (int64_t)magnitude;
	}
	else if (magnitude == (uint64_t)INT64_MAX + 1)
	{
		*out = INT64_MIN;
	}
	else
	{
		*out = -(int64_t)magnitude;
	}
	return DD_OK;
}

static const command_spec* find_command(int argc, char** argv, int* first, bool* help_only)
{
	size_t j;
	for (j = 0; j < sizeof commands / sizeof commands[0]; ++j)
	{
		if (!same(argv[1], commands[j].command))
		{
			continue;
		}
		if (argc == 3 && same(argv[2], "--help"))
		{
			*help_only = true;
			return NULL;
		}
		if (commands[j].action != NULL)
		{
			if (argc < 3 || !same(argv[2], commands[j].action))
			{
				continue;
			}
			*first = 3;
		}
		return &commands[j];
	}
	return NULL;
}

static dd_status parse_options(int argc, char** argv, int first, cli_args* a, dd_error* e)
{
	int i;
	for (i = first; i < argc; ++i)
	{
		size_t j = 0;
		while (j < OPTION_COUNT && !same(argv[i], option_names[j]))
		{
			j += 1;
		}
		if (j == OPTION_COUNT || (a->seen & bit((cli_option)j)) != 0 ||
		    ((a->spec->required | a->spec->optional) & bit((cli_option)j)) == 0)
		{
			return fail(e, DD_INVALID_ARGUMENT, "Unknown, duplicate, or inapplicable option");
		}
		a->seen |= bit((cli_option)j);
		if (j == ALL_FORMS || j == RECENT_ONLY || j == LATEST)
		{
			continue;
		}
		i += 1;
		if (i == argc || argv[i][0] == '\0' || strncmp(argv[i], "--", 2) == 0)
		{
			return fail(e, DD_INVALID_ARGUMENT, "Missing option value");
		}
		a->values[j] = argv[i];
	}
	return DD_OK;
}

static dd_status parse_cik(cli_args* a, dd_error* e)
{
	dd_string text = arg(a, CIK);
	size_t j;
	if (text.len == 0 || text.len > 10)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Invalid CIK");
	}
	for (j = 0; j < text.len; ++j)
	{
		if (text.p[j] < '0' || text.p[j] > '9')
		{
			return fail(e, DD_INVALID_ARGUMENT, "Invalid CIK");
		}
		a->cik = a->cik * 10 + (uint64_t)(text.p[j] - '0');
	}
	return a->cik != 0 ? DD_OK : fail(e, DD_INVALID_ARGUMENT, "Invalid CIK");
}

static dd_status parse_args(int argc, char** argv, cli_args* a, dd_error* e)
{
	int i;
	int first = 2;
	dd_status s;
	if (argc < 1 || argv == NULL)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Invalid arguments");
	}
	for (i = 0; i < argc; ++i)
	{
		if (argv[i] == NULL)
		{
			return fail(e, DD_INVALID_ARGUMENT, "Invalid arguments");
		}
	}
	if (argc == 1 || (argc == 2 && (same(argv[1], "--help") || same(argv[1], "help"))))
	{
		a->help = true;
		return DD_OK;
	}
	a->spec = find_command(argc, argv, &first, &a->help);
	if (a->help)
	{
		return DD_OK;
	}
	if (a->spec == NULL)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Unknown command");
	}
	if (argc == first + 1 && same(argv[first], "--help"))
	{
		a->help = true;
		return DD_OK;
	}
	s = parse_options(argc, argv, first, a, e);
	if (s != DD_OK)
	{
		return s;
	}
	if ((a->seen & a->spec->required) != a->spec->required || (has(a, FORM) && has(a, ALL_FORMS)))
	{
		return fail(e, DD_INVALID_ARGUMENT, "Missing or conflicting options");
	}
	a->local = a->spec->id == CONVERT || a->spec->id == XBRL ||
	           ((a->spec->id == CFTC || a->spec->id == FINRA) && has(a, FILE_PATH));
	if (a->local && (a->seen & NETWORK) != 0)
	{
		return fail(e, DD_INVALID_ARGUMENT, "Network options in local mode");
	}
	if (has(a, ENV_DIR) && !absolute_directory(a->values[ENV_DIR]))
	{
		return fail(e, DD_INVALID_ARGUMENT, "Expected absolute environment directory");
	}
	if (has(a, CIK))
	{
		s = parse_cik(a, e);
		if (s != DD_OK)
		{
			return s;
		}
	}
	if (has(a, KNOWN_AT) && integer_arg(arg(a, KNOWN_AT), &a->known_at, e) != DD_OK)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (a->spec->id == CFTC || a->spec->id == FINRA)
	{
		if (has(a, URL) == has(a, FILE_PATH))
		{
			return fail(e, DD_INVALID_ARGUMENT, "Choose one URL or file");
		}
		if (has(a, DELIMITER) && !same(a->values[DELIMITER], "csv") && !same(a->values[DELIMITER], "tsv"))
		{
			return fail(e, DD_INVALID_ARGUMENT, "Invalid delimiter");
		}
	}
	return DD_OK;
}

/* A credential: the flag, else the process's environment, else the .env when one was loaded; empty when none has it. */
static dd_status credential(const cli_run* r, cli_option key, const char* name, const fg_env* env, dd_string* out,
                            dd_error* e)
{
	dd_string process = dd_string_make(NULL, 0);
	if (has(r->args, key))
	{
		*out = arg(r->args, key);
		return DD_OK;
	}
	if (r->env->environment != NULL)
	{
		process = r->env->environment(r->env->environment_ctx, name);
	}
	if (process.len != 0)
	{
		*out = process;
		return DD_OK;
	}
	if (env != NULL)
	{
		dd_status s = fg_env_get(env, dd_string_cstr(name), out, e);
		if (s != DD_NOT_FOUND)
		{
			return s;
		}
	}
	*out = dd_string_make(NULL, 0);
	return DD_OK;
}

/* ---- Output ------------------------------------------------------------------------------------------------- */

static dd_status write_text(FILE* out, dd_string text, bool newline, dd_error* e)
{
	if ((text.len != 0 && fwrite(text.p, 1, text.len, out) != text.len) || (newline && fputc('\n', out) == EOF) ||
	    fflush(out) == EOF || ferror(out) != 0)
	{
		return fail(e, DD_IO, "Output write failed");
	}
	return DD_OK;
}

/* tree as compact JSON and a newline, its text in arena only while it is written. */
static dd_status write_json(FILE* out, const fg_json* tree, dd_arena* arena, dd_error* e)
{
	dd_arena_mark mark = dd_arena_save(arena);
	dd_memory_file text;
	dd_status s;
	dd_memory_file_growable(&text, arena);
	s = fg_json_write(tree, &text, e);
	if (s == DD_OK)
	{
		s = write_text(out, dd_string_make(text.p, text.len), true, e);
	}
	dd_arena_restore(arena, mark);
	return s;
}

/* A record being built in arena: the first failure is kept, and every later field skipped. */
typedef struct record_writer
{
	dd_arena* arena;
	fg_json* object;
	dd_error* error;
	dd_status status;
} record_writer;

static record_writer record_begin(dd_arena* arena, dd_error* e)
{
	record_writer w;
	w.arena = arena;
	w.object = NULL;
	w.error = e;
	w.status = fg_json_new(FG_JSON_OBJECT, arena, &w.object, e);
	return w;
}

static void member(record_writer* w, const char* key, fg_json* value, dd_status s)
{
	if (w->status == DD_OK)
	{
		w->status = s;
	}
	if (w->status == DD_OK)
	{
		w->status = fg_json_set(w->object, dd_string_cstr(key), value, w->error);
	}
}

static void string_field(record_writer* w, const char* key, dd_string value)
{
	fg_json* node = NULL;
	dd_status s;
	if (w->status != DD_OK)
	{
		return;
	}
	s = fg_json_new_string(value, w->arena, &node, w->error);
	member(w, key, node, s);
}

static void decimal_field(record_writer* w, const char* key, dd_string value)
{
	fg_json* node = NULL;
	dd_status s;
	if (w->status != DD_OK)
	{
		return;
	}
	s = fg_json_new_number(value, w->arena, &node, w->error);
	member(w, key, node, s);
}

static void i64_field(record_writer* w, const char* key, int64_t value)
{
	fg_json* node = NULL;
	dd_status s;
	if (w->status != DD_OK)
	{
		return;
	}
	s = fg_json_new_i64(value, w->arena, &node, w->error);
	member(w, key, node, s);
}

static void u64_field(record_writer* w, const char* key, uint64_t value)
{
	fg_json* node = NULL;
	dd_status s;
	if (w->status != DD_OK)
	{
		return;
	}
	s = fg_json_new_u64(value, w->arena, &node, w->error);
	member(w, key, node, s);
}

static void bool_field(record_writer* w, const char* key, bool value)
{
	fg_json* node = NULL;
	dd_status s;
	if (w->status != DD_OK)
	{
		return;
	}
	s = fg_json_new_bool(value, w->arena, &node, w->error);
	member(w, key, node, s);
}

static void null_field(record_writer* w, const char* key)
{
	fg_json* node = NULL;
	dd_status s;
	if (w->status != DD_OK)
	{
		return;
	}
	s = fg_json_new(FG_JSON_NULL, w->arena, &node, w->error);
	member(w, key, node, s);
}

static void optional_time(record_writer* w, const char* key, bool present, int64_t value)
{
	if (present)
	{
		i64_field(w, key, value);
	}
	else
	{
		null_field(w, key);
	}
}

/* A double as the shortest exact decimal that reads back the same; NaN is null. The CLI never sets a locale, so the
   decimal mark is '.', and a ',' some locale would write is made one. */
static void double_field(record_writer* w, const char* key, double value)
{
	char number[128];
	size_t i;
	int n;
	if (w->status != DD_OK)
	{
		return;
	}
	if (isnan(value))
	{
		null_field(w, key);
		return;
	}
	if (!isfinite(value))
	{
		w->status = fail(w->error, DD_LIMIT, "Nonfinite output number");
		return;
	}
	n = snprintf(number, sizeof number, "%.*g", DBL_DECIMAL_DIG, value);
	if (n < 0 || (size_t)n >= sizeof number)
	{
		w->status = fail(w->error, DD_LIMIT, "Output number too long");
		return;
	}
	for (i = 0; i < (size_t)n; ++i)
	{
		if (number[i] == ',')
		{
			number[i] = '.';
		}
	}
	decimal_field(w, key, dd_string_make((const uint8_t*)number, (size_t)n));
}

static dd_status record_finish(record_writer* w, FILE* out)
{
	return w->status == DD_OK ? write_json(out, w->object, w->arena, w->error) : w->status;
}

/* ---- Records ------------------------------------------------------------------------------------------------ */

static dd_status filing_record(void* user, const fg_sec_filing* f, dd_error* e)
{
	cli_run* r = (cli_run*)user;
	dd_arena_mark mark = dd_arena_save(&r->arena);
	record_writer w = record_begin(&r->arena, e);
	dd_status s;
	u64_field(&w, "cik", f->cik);
	string_field(&w, "accession", f->accession);
	string_field(&w, "form", f->form);
	string_field(&w, "filing_date", f->filing_date);
	string_field(&w, "primary_document", f->primary_document);
	string_field(&w, "report_date", f->report_date);
	string_field(&w, "acceptance_datetime", f->acceptance_datetime);
	s = record_finish(&w, r->out);
	dd_arena_restore(&r->arena, mark);
	return s;
}

static dd_status fred_record(void* user, const fg_fred_observation* o, dd_error* e)
{
	cli_run* r = (cli_run*)user;
	dd_arena_mark mark = dd_arena_save(&r->arena);
	record_writer w = record_begin(&r->arena, e);
	dd_status s;
	string_field(&w, "series_id", o->series_id);
	string_field(&w, "value_text", o->value_text);
	if (o->has_value)
	{
		decimal_field(&w, "value", o->value_text);
	}
	else
	{
		null_field(&w, "value");
	}
	bool_field(&w, "has_value", o->has_value);
	i64_field(&w, "observation_date", o->observation_date);
	i64_field(&w, "realtime_start", o->realtime_start);
	i64_field(&w, "realtime_end", o->realtime_end);
	bool_field(&w, "is_first_release", o->is_first_release);
	optional_time(&w, "knowledge_time", o->has_knowledge_time, o->knowledge_time);
	s = record_finish(&w, r->out);
	dd_arena_restore(&r->arena, mark);
	return s;
}

static dd_status cftc_record(void* user, const fg_cftc_record* c, dd_error* e)
{
	static const char* const keys[] = {"dealer_long",     "dealer_short",   "asset_mgr_long",
	                                   "asset_mgr_short", "lev_money_long", "lev_money_short"};
	cli_run* r = (cli_run*)user;
	dd_arena_mark mark = dd_arena_save(&r->arena);
	record_writer w = record_begin(&r->arena, e);
	uint64_t values[6];
	size_t i;
	dd_status s;
	values[0] = c->dealer_long;
	values[1] = c->dealer_short;
	values[2] = c->asset_mgr_long;
	values[3] = c->asset_mgr_short;
	values[4] = c->lev_money_long;
	values[5] = c->lev_money_short;
	string_field(&w, "market", c->market);
	i64_field(&w, "report_date", c->report_date);
	optional_time(&w, "knowledge_time", c->has_knowledge_time, c->knowledge_time);
	u64_field(&w, "open_interest", c->open_interest);
	u64_field(&w, "present", c->present);
	for (i = 0; i < 6; ++i)
	{
		if ((c->present & ((uint32_t)1 << i)) != 0)
		{
			u64_field(&w, keys[i], values[i]);
		}
		else
		{
			null_field(&w, keys[i]);
		}
	}
	s = record_finish(&w, r->out);
	dd_arena_restore(&r->arena, mark);
	return s;
}

static dd_status finra_record(void* user, const fg_finra_record* f, dd_error* e)
{
	cli_run* r = (cli_run*)user;
	dd_arena_mark mark = dd_arena_save(&r->arena);
	record_writer w = record_begin(&r->arena, e);
	dd_status s;
	i64_field(&w, "month_date", f->month_date);
	optional_time(&w, "knowledge_time", f->has_knowledge_time, f->knowledge_time);
	bool_field(&w, "has_debit_balances", f->has_debit_balances);
	if (f->has_debit_balances)
	{
		double_field(&w, "debit_balances", f->debit_balances);
	}
	else
	{
		null_field(&w, "debit_balances");
	}
	string_field(&w, "debit_text", f->debit_text);
	s = record_finish(&w, r->out);
	dd_arena_restore(&r->arena, mark);
	return s;
}

/* ---- Commands ----------------------------------------------------------------------------------------------- */

static dd_status sec_tickers(cli_run* r, bool map, dd_error* e)
{
	fg_json* tree = NULL;
	uint64_t cik = 0;
	record_writer w;
	dd_status s = fg_sec_tickers(r->client, &r->arena, &r->scratch, &tree, e);
	if (s != DD_OK || !map)
	{
		return s == DD_OK ? write_json(r->out, tree, &r->arena, e) : s;
	}
	s = fg_sec_ticker_cik(tree, arg(r->args, TICKER), &cik, e);
	if (s != DD_OK)
	{
		return s;
	}
	w = record_begin(&r->arena, e);
	string_field(&w, "ticker", arg(r->args, TICKER));
	u64_field(&w, "cik", cik);
	return record_finish(&w, r->out);
}

static dd_status sec_filings(cli_run* r, dd_error* e)
{
	fg_sec_filings_options o;
	dd_string form = arg(r->args, FORM);
	memset(&o, 0, sizeof o);
	o.since = arg(r->args, SINCE);
	o.recent_only = has(r->args, RECENT_ONLY);
	if (has(r->args, FORM) || has(r->args, ALL_FORMS))
	{
		o.forms = &form;
	}
	o.form_count = has(r->args, FORM) ? 1 : 0;
	return fg_sec_filings(r->client, r->args->cik, &o, &r->scratch, filing_record, r, e);
}

/* The HTML a document command works on: the local file, or the filing's document from SEC; into arena. */
static dd_status document_text(cli_run* r, dd_string* text, dd_error* e)
{
	if (r->args->local)
	{
		return fg_os_read_file(arg(r->args, FILE_PATH), MAX_LOCAL_FILE, &r->arena, text, e);
	}
	return fg_sec_filing_fetch(r->client, r->args->cik, arg(r->args, ACCESSION), arg(r->args, DOCUMENT), &r->arena,
	                           text, e);
}

static dd_status documents(cli_run* r, cli_command command, dd_error* e)
{
	dd_string text = dd_string_make(NULL, 0);
	fg_json* tree = NULL;
	dd_status s = document_text(r, &text, e);
	if (s != DD_OK)
	{
		return s;
	}
	if (command == SEC_DOCUMENT)
	{
		record_writer w = record_begin(&r->arena, e);
		u64_field(&w, "cik", r->args->cik);
		string_field(&w, "accession", arg(r->args, ACCESSION));
		string_field(&w, "document", arg(r->args, DOCUMENT));
		string_field(&w, "html", text);
		return record_finish(&w, r->out);
	}
	if (command == CONVERT || command == SEC_MARKDOWN)
	{
		dd_memory_file markdown;
		dd_memory_file_growable(&markdown, &r->arena);
		s = fg_html_to_markdown(text, &r->scratch, &markdown, e);
		return s == DD_OK ? write_text(r->out, dd_string_make(markdown.p, markdown.len), false, e) : s;
	}
	s = fg_xbrl_extract(text, &r->arena, &r->scratch, &tree, e);
	return s == DD_OK ? write_json(r->out, tree, &r->arena, e) : s;
}

static dd_status fred(cli_run* r, dd_string key, dd_error* e)
{
	fg_fred_options o;
	memset(&o, 0, sizeof o);
	o.series_id = arg(r->args, SERIES);
	o.api_key = key;
	o.observation_start = arg(r->args, START);
	o.observation_end = arg(r->args, END);
	o.vintage = has(r->args, LATEST) ? FG_FRED_LATEST : FG_FRED_FIRST_RELEASE;
	return fg_fred_observations(r->client, &o, &r->scratch, fred_record, r, e);
}

static dd_status positioning(cli_run* r, cli_command command, dd_error* e)
{
	fg_positioning_options o;
	dd_string text = dd_string_make(NULL, 0);
	dd_status s;
	memset(&o, 0, sizeof o);
	o.delimiter = FG_DELIMITER_COMMA;
	if (has(r->args, DELIMITER) && same(r->args->values[DELIMITER], "tsv"))
	{
		o.delimiter = FG_DELIMITER_TAB;
	}
	o.known_date_column = arg(r->args, KNOWN_COLUMN);
	o.has_known_at = has(r->args, KNOWN_AT);
	o.known_at = r->args->known_at;
	o.market_contains = arg(r->args, MARKET_CONTAINS);
	if (!r->args->local)
	{
		return command == CFTC ? fg_cftc_fetch(r->client, arg(r->args, URL), &o, &r->scratch, cftc_record, r, e)
		                       : fg_finra_fetch(r->client, arg(r->args, URL), &o, &r->scratch, finra_record, r, e);
	}
	s = fg_os_read_file(arg(r->args, FILE_PATH), MAX_LOCAL_FILE, &r->arena, &text, e);
	if (s != DD_OK)
	{
		return s;
	}
	return command == CFTC ? fg_cftc_parse(text, &o, &r->scratch, cftc_record, r, e)
	                       : fg_finra_parse(text, &o, &r->scratch, finra_record, r, e);
}

static dd_status execute(cli_run* r, dd_string fred_key, dd_error* e)
{
	cli_command command = r->args->spec->id;
	switch (command)
	{
	case SEC_TICKERS: return sec_tickers(r, false, e);
	case SEC_MAP: return sec_tickers(r, true, e);
	case SEC_FACTS:
	{
		fg_json* tree = NULL;
		dd_status s = fg_sec_companyfacts(r->client, r->args->cik, &r->arena, &r->scratch, &tree, e);
		return s == DD_OK ? write_json(r->out, tree, &r->arena, e) : s;
	}
	case SEC_FILINGS: return sec_filings(r, e);
	case SEC_DOCUMENT:
	case SEC_MARKDOWN:
	case SEC_XBRL:
	case CONVERT:
	case XBRL: return documents(r, command, e);
	case FRED: return fred(r, fred_key, e);
	case CFTC:
	case FINRA: return positioning(r, command, e);
	}
	return fail(e, DD_INVALID_ARGUMENT, "Unknown command");
}

/* The credentials and the client a network command needs; the .env, when --env-dir names one, in arena. */
static dd_status open_client(cli_run* r, dd_string* fred_key, dd_error* e)
{
	fg_client_config config;
	fg_env env;
	bool loaded = false;
	dd_status s = DD_OK;
	memset(&config, 0, sizeof config);
	memset(&env, 0, sizeof env);
	if (has(r->args, ENV_DIR))
	{
		s = fg_os_env_load_upward(arg(r->args, ENV_DIR), ENV_LEVELS, &r->arena, &r->scratch, &env, (dd_slice_u8){0}, e);
		loaded = s == DD_OK;
		/* No .env is not a failure: the flag or the process's environment may still supply the credentials. */
		if (s == DD_NOT_FOUND)
		{
			s = DD_OK;
		}
	}
	config.user_agent = arg(r->args, USER_AGENT);
	if (s == DD_OK && r->args->spec->id <= SEC_XBRL)
	{
		s = credential(r, USER_AGENT, "SEC_USER_AGENT", loaded ? &env : NULL, &config.user_agent, e);
		if (s == DD_OK && config.user_agent.len == 0)
		{
			s = fail(e, DD_INVALID_ARGUMENT, "SEC requires User-Agent");
		}
	}
	if (s == DD_OK && r->args->spec->id == FRED)
	{
		s = credential(r, API_KEY, "FRED_API_KEY", loaded ? &env : NULL, fred_key, e);
		if (s == DD_OK && fred_key->len == 0)
		{
			s = fail(e, DD_INVALID_ARGUMENT, "FRED requires API key");
		}
	}
	if (s == DD_OK && r->env->transport == NULL)
	{
		s = fg_os_transport_open(r->env->alloc, &r->system, e);
		r->opened = s == DD_OK;
	}
	if (s != DD_OK)
	{
		return s;
	}
	config.transport = r->env->transport != NULL ? r->env->transport : &r->system;
	config.clock = r->env->clock.now_ms != NULL ? r->env->clock : fg_os_clock();
	return fg_client_create(&config, r->env->alloc, &r->client, e);
}

static void run_close(cli_run* r)
{
	fg_client_destroy(r->client, r->env->alloc);
	if (r->opened)
	{
		fg_os_transport_close(&r->system, r->env->alloc);
	}
	dd_arena_free(&r->scratch);
	dd_arena_free(&r->arena);
}

static dd_status run(const fg_cli_env* env, const cli_args* a, dd_error* e)
{
	cli_run r;
	dd_string fred_key = dd_string_make(NULL, 0);
	dd_status s = DD_OK;
	memset(&r, 0, sizeof r);
	r.env = env;
	r.args = a;
	r.out = env->output;
	dd_arena_init_growable(&r.arena, env->alloc, 0);
	dd_arena_init_growable(&r.scratch, env->alloc, 0);
	if (!a->local)
	{
		s = open_client(&r, &fred_key, e);
	}
	if (s == DD_OK)
	{
		s = execute(&r, fred_key, e);
	}
	if (s == DD_OK && (fflush(r.out) == EOF || ferror(r.out) != 0))
	{
		s = fail(e, DD_IO, "Output write failed");
	}
	run_close(&r);
	return s;
}

int fg_cli_run(int argc, char** argv, const fg_cli_env* env)
{
	cli_args a;
	dd_error e;
	dd_status s;
	if (env == NULL || env->output == NULL || env->errors == NULL)
	{
		return (int)DD_INVALID_ARGUMENT;
	}
	memset(&a, 0, sizeof a);
	memset(&e, 0, sizeof e);
	s = parse_args(argc, argv, &a, &e);
	if (s == DD_OK && a.help)
	{
		size_t i;
		for (i = 0; i < sizeof help / sizeof help[0] && s == DD_OK; ++i)
		{
			s = write_text(env->output, dd_string_cstr(help[i]), false, &e);
		}
	}
	else if (s == DD_OK && env->alloc == NULL)
	{
		s = fail(&e, DD_INVALID_ARGUMENT, "The CLI needs an allocator");
	}
	else if (s == DD_OK)
	{
		s = run(env, &a, &e);
	}
	/* A transport, even an injected one, may echo a credential in its words: they, the URLs, the bodies and the
	   arguments are never printed. */
	if (s != DD_OK)
	{
		dd_string name = dd_status_name(s);
		if (fprintf(env->errors, "libfindata: %.*s; see --help for syntax and requirements\n", (int)name.len,
		            (const char*)name.p) < 0 ||
		    fflush(env->errors) == EOF || ferror(env->errors) != 0)
		{
			return (int)DD_IO;
		}
	}
	return (int)s;
}
