#include "sysutil.h"
#include <stdlib.h>

/*===========================================================================*
 *				env_table_size				     *
 *===========================================================================*/
int env_table_size(const char *param, int def, int min, int max, int warn)
{
/* Give the number of entries of a table that a service allocates at the
 * start: the value of the boot parameter 'param', or 'def' if it is not set.
 * The result is 'def' for a value that is not a number, and the nearest limit
 * for a value that is not between 'min' and 'max'. If 'warn' is set, a value
 * that is not correct gives a message.
 */
  char buf[32], *end;
  long value;

  if (env_get_param(param, buf, sizeof(buf)) != OK)
	return def;
  value = strtol(buf, &end, 10);
  if (end == buf || *end != '\0') {
	if (warn)
		printf("boot parameter %s=%s is not a number: the value is "
		    "%d\n", param, buf, def);
	return def;
  }
  if (value < min || value > max) {
	value = (value < min) ? min : max;
	if (warn)
		printf("boot parameter %s must be between %d and %d: the "
		    "value is %ld\n", param, min, max, value);
  }
  return (int)value;
}
