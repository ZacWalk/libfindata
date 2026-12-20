/* findata_tests_main.c - libfindata's test program: every suite, run as dd_test_main runs them, after taking
   --loopback URL off the command line - the server tests/transport-loopback.ps1 starts, which dd_test_main would read
   as a name pattern. CTest runs each suite in a working directory of its own, with --data the fixtures folder.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

const char* fg_test_loopback = NULL;

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&fg_core_suite, &fg_data_suite, &fg_sec_suite,      &fg_sources_suite,
	                                              &fg_cli_suite,  &fg_os_suite,   &fg_transport_suite};
	int kept = 0;
	int i;
	for (i = 0; i < argc; ++i)
	{
		if (strcmp(argv[i], "--loopback") == 0 && i + 1 < argc)
		{
			fg_test_loopback = argv[i + 1];
			i += 1;
			continue;
		}
		argv[kept] = argv[i];
		kept += 1;
	}
	return dd_test_main(kept, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
