// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal ION exerciser for the 5.10 vangogh bring-up.
 *
 * Queries the heap table and allocates from the requested qcom heap ids so
 * a broken vendor-heap port shows up as a kernel oops/log instead of a
 * silent userspace failure.  Run with no arguments to query + allocate from
 * the default set, or pass heap ids (e.g. "25 27 22 19 9").
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct ion_allocation_data {
	uint64_t len;
	uint32_t heap_id_mask;
	uint32_t flags;
	uint32_t fd;
	uint32_t unused;
};

struct ion_heap_data {
	char name[32];
	uint32_t type;
	uint32_t heap_id;
	uint32_t reserved0;
	uint32_t reserved1;
	uint32_t reserved2;
};

struct ion_heap_query {
	uint32_t cnt;
	uint32_t reserved0;
	uint64_t heaps;
	uint32_t reserved1;
	uint32_t reserved2;
};

#define ION_IOC_MAGIC		'I'
#define ION_IOC_ALLOC		_IOWR(ION_IOC_MAGIC, 0, \
				      struct ion_allocation_data)
#define ION_IOC_HEAP_QUERY	_IOWR(ION_IOC_MAGIC, 8, \
				      struct ion_heap_query)

static void query_heaps(int fd)
{
	struct ion_heap_data heaps[64];
	struct ion_heap_query q;

	memset(heaps, 0, sizeof(heaps));
	memset(&q, 0, sizeof(q));
	q.cnt = 64;
	q.heaps = (uint64_t)(uintptr_t)heaps;

	if (ioctl(fd, ION_IOC_HEAP_QUERY, &q) < 0) {
		printf("HEAP_QUERY failed: errno=%d (%s)\n", errno,
		       strerror(errno));
		return;
	}
	printf("HEAP_QUERY cnt=%u\n", q.cnt);
	for (uint32_t i = 0; i < q.cnt && i < 64; i++)
		printf("  heap[%u] name=%.32s type=%u id=%u\n", i,
		       heaps[i].name, heaps[i].type, heaps[i].heap_id);
}

static int try_alloc(int fd, unsigned int heap, size_t len)
{
	struct ion_allocation_data a;
	int ret;

	memset(&a, 0, sizeof(a));
	a.len = len;
	a.heap_id_mask = 1u << heap;
	a.flags = 0;

	ret = ioctl(fd, ION_IOC_ALLOC, &a);
	if (ret < 0) {
		printf("ALLOC heap=%u len=%zu -> errno=%d (%s)\n", heap, len,
		       errno, strerror(errno));
		return -1;
	}

	printf("ALLOC heap=%u len=%zu -> fd=%d\n", heap, len, a.fd);

	/* Touch the mapping so map_user / page setup runs too. */
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, a.fd, 0);
	if (p == MAP_FAILED) {
		printf("  mmap -> errno=%d (%s)\n", errno, strerror(errno));
	} else {
		memset(p, 0xa5, len);
		printf("  mmap+touch ok\n");
		munmap(p, len);
	}
	return a.fd;
}

int main(int argc, char **argv)
{
	static const unsigned int def_heaps[] = { 25, 27, 22, 19, 9, 10, 14 };
	int fd = open("/dev/ion", O_RDWR);

	if (fd < 0) {
		printf("open /dev/ion failed: errno=%d (%s)\n", errno,
		       strerror(errno));
		return 1;
	}

	query_heaps(fd);

	if (argc > 1) {
		for (int i = 1; i < argc; i++) {
			unsigned int heap = strtoul(argv[i], NULL, 0);

			try_alloc(fd, heap, 1 << 20);
		}
	} else {
		for (unsigned int i = 0; i < sizeof(def_heaps) / sizeof(def_heaps[0]); i++)
			try_alloc(fd, def_heaps[i], 1 << 20);
	}

	close(fd);
	printf("DONE\n");
	return 0;
}
