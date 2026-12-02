/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <kern/clock.h>
#include "PieInput.h"

uint64_t
PieInputInterval(uint32_t us)
{
	uint64_t ticks;
	nanoseconds_to_absolutetime((uint64_t)us * 1000, &ticks);
	return ticks != 0 ? ticks : 1;
}

uint64_t
PieInputNanoseconds(uint64_t ticks)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(ticks, &ns);
	return ns;
}

bool
PieInputTree::load(void)
{
	api = { this, property, child, parent, find, 1 };
	entries = OSArray::withCapacity(512);
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	IORegistryIterator *it = root != NULL ?
	    IORegistryIterator::iterateOver(root, gIODTPlane, kIORegistryIterateRecursively) : NULL;
	bool success = false;
	for (unsigned attempt = 0; entries != NULL && it != NULL && attempt < 3 && !success; attempt++) {
		entries->flushCollection();
		it->reset();
		bool room = entries->setObject(root);
		IORegistryEntry *e;
		while (room && (e = it->getNextObject()) != NULL) {
			if (entries->getNextIndexOfObject(e, 0) != (unsigned)-1) { continue; }
			room = entries->getCount() < PI_TREE_NODES && entries->setObject(e);
		}
		for (unsigned i = 0; room && i < entries->getCount(); i++) {
			IORegistryEntry *up = entry(i + 1)->getParentEntry(gIODTPlane);
			unsigned index = up != NULL ? entries->getNextIndexOfObject(up, 0) : (unsigned)-1;
			parents[i] = index == (unsigned)-1 ? 0 : index + 1;
		}
		success = room && it->isValid();
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(root);
	return success;
}

void
PieInputTree::clear(void)
{
	OSSafeReleaseNULL(entries);
}

IORegistryEntry *
PieInputTree::entry(pi_node n) const
{
	return n != 0 && entries != NULL && n <= entries->getCount() ?
	    OSDynamicCast(IORegistryEntry, entries->getObject((unsigned)n - 1)) : NULL;
}

const void *
PieInputTree::property(void *context, pi_node n, const char *key, size_t *length)
{
	PieInputTree *self = (PieInputTree *)context;
	IORegistryEntry *e = self->entry(n);
	OSData *d = e != NULL ? OSDynamicCast(OSData, e->getProperty(key)) : NULL;
	*length = d != NULL ? d->getLength() : 0;
	return d == NULL ? NULL : *length != 0 ? d->getBytesNoCopy() : "";
}

pi_node
PieInputTree::child(void *context, pi_node n, unsigned index)
{
	PieInputTree *self = (PieInputTree *)context;
	for (unsigned i = 0; self->entries != NULL && i < self->entries->getCount(); i++) {
		if (self->parents[i] == n && index-- == 0) { return i + 1; }
	}
	return 0;
}

pi_node
PieInputTree::parent(void *context, pi_node n)
{
	PieInputTree *self = (PieInputTree *)context;
	return self->entry(n) != NULL ? self->parents[n - 1] : 0;
}

pi_node
PieInputTree::find(void *context, uint32_t handle)
{
	PieInputTree *self = (PieInputTree *)context;
	for (unsigned i = 0; self->entries != NULL && i < self->entries->getCount(); i++) {
		uint32_t value;
		if (pi_phandle(&self->api, i + 1, &value) && value == handle) { return i + 1; }
	}
	return 0;
}
