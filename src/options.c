#include <rb/options.h>

#include <string.h>

#define RB_OPTION_LONG(tag, name, has_arg) { name, has_arg, 0, OPT_##tag },
const struct option rb_longopts[] = {
	RB_OPTION_LIST(RB_OPTION_LONG)
	{ 0, 0, 0, 0 },
};
#undef RB_OPTION_LONG

int rb_option_takes_arg(const char *arg)
{
	if (!arg || arg[0] != '-' || arg[1] != '-')
		return 0;
	const char *name = arg + 2;
	for (size_t i = 0; rb_longopts[i].name; i++) {
		if (strcmp(rb_longopts[i].name, name) == 0)
			return rb_longopts[i].has_arg == required_argument;
	}
	return 0;
}
