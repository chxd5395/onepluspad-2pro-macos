// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "CounterHeap.h"

constexpr NSUInteger entryBytes = sizeof(MTL4TimestampHeapEntry);

@implementation AdrenoCounterHeap

@synthesize label = _label, count = _count, type = _type;

- (instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTL4CounterHeapDescriptor *)descriptor {
    if (!(self = [super init])) return nil;
    _count = descriptor.count;
    _type = descriptor.type;
    const MTLResourceOptions options = MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked;
    _entries = (AdrenoBuffer *)[device newBufferWithLength:_count * entryBytes options:options];
    return _entries ? self : nil;
}

- (uint64_t)addressOf:(NSUInteger)index { return _entries->_address + index * entryBytes; }

- (NSData *)resolveCounterRange:(NSRange)range {
    return [NSData dataWithBytes:static_cast<char *>(_entries.contents) + range.location * entryBytes length:range.length * entryBytes];
}
- (void)invalidateCounterRange:(NSRange)range {
    memset(static_cast<char *>(_entries.contents) + range.location * entryBytes, 0, range.length * entryBytes);
}

@end
