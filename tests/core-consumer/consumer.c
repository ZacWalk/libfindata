#include "fg.h"

int main(void)
{
	return fg_utf8_valid(dd_string_cstr("findata"), false) ? 0 : 1;
}
