#include <stdio.h>

extern "C" int rust_test();

int main()
{
	printf("c++: calling rust\n");
	int r = rust_test();
	printf("c++: rust returned %d\n", r);
	return r;
}
