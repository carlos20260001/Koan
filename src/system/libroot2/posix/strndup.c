/*
 * Copyright 2009, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


// The BeOS-compatible NULL handling below trips -Wnonnull-compare
// because the compiler knows the POSIX prototypes by heart.
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wnonnull-compare"
#endif
#include <string.h>
#include <stdlib.h>


char*
strndup(const char* string, size_t size)
{
	// While POSIX does not mention it, we handle NULL pointers gracefully
	// glibc's <string.h> declares the argument nonnull, which lets the
	// optimizer delete the test below (the pragma above only silences the
	// warning); the empty asm hides that knowledge from it, so a NULL
	// string, such as BParameter's NULL unit, is not dereferenced.
#if defined(__GNUC__)
	__asm__("" : "+r" (string));
#endif
	if (string == NULL)
		return NULL;

	size_t length = strnlen(string, size);
	char* copied = (char*)malloc(length + 1);
	if (copied == NULL)
		return NULL;

	memcpy(copied, string, length);
	copied[length] = '\0';

	return copied;
}
