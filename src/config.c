#define _GNU_SOURCE
#include <rb/rb.h>

#include <stdlib.h>
#include <string.h>

/*
 * Architecture and repository-URL-template helpers.  The tool is
 * distribution-unaware, so these are small, built-in mappings rather than
 * anything loaded from a profile.
 */
const char *arch_canon(const char *arch)
{
	if (!arch)
		return arch;
	if (strcmp(arch, "amd64") == 0)
		return "x86_64";
	if (strcmp(arch, "arm64") == 0)
		return "aarch64";
	return arch;
}

const char *arch_basearch(const char *arch)
{
	if (!arch)
		return arch;
	if (strcmp(arch, "i386") == 0 || strcmp(arch, "i486") == 0 ||
	    strcmp(arch, "i586") == 0 || strcmp(arch, "i686") == 0 ||
	    strcmp(arch, "athlon") == 0)
		return "i386";
	return arch;
}

static void replace_all(char **buf, const char *token, const char *value)
{
	if (!value)
		return;
	char *s = *buf;
	size_t tl = strlen(token), vl = strlen(value);
	char *out = xmalloc(1);
	size_t outlen = 0;
	for (char *p = s; *p;) {
		if (strncmp(p, token, tl) == 0) {
			out = xrealloc(out, outlen + vl + 1);
			memcpy(out + outlen, value, vl);
			outlen += vl;
			p += tl;
		} else {
			out = xrealloc(out, outlen + 2);
			out[outlen++] = *p++;
		}
	}
	out[outlen] = 0;
	free(s);
	*buf = out;
}

char *tmpl_expand(const char *tpl, const char *arch, const char *basearch)
{
	if (!tpl)
		return xstrdup("");
	char *s = xstrdup(tpl);
	replace_all(&s, "{arch}", arch);
	replace_all(&s, "{basearch}", basearch);
	return s;
}
