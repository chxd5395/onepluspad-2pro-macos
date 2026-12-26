// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "ArgumentTable.h"

@implementation AdrenoArgumentTable {
    AdrenoDevice *__unsafe_unretained _device;
    NSMutableDictionary<NSNumber *, AdrenoTexture *> *_special;         // that are bound
}

- (instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTL4ArgumentTableDescriptor *)descriptor {
    if ((self = [super initWithDescriptor:descriptor device:device])) _device = device;
    return self;
}

- (void)setAddress:(MTLGPUAddress)address atIndex:(NSUInteger)index { [self setAddress:address attributeStride:0 atIndex:index]; }
- (void)setAddress:(MTLGPUAddress)address attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index {
    _arguments.setAddress(address, UINT32_MAX, index, stride);
}
- (void)setTexture:(MTLResourceID)texture atIndex:(NSUInteger)index {
    AdrenoTexture *special = [_device specialTextureAt:texture];
    if (special && !_special) _special = [NSMutableDictionary dictionary];
    if (_special) _special[@(index)] = special;
    if (special) _arguments.setTexture(special, index);
    else _arguments.setTextureSlot(uint32_t(texture._impl), index);
}
- (void)setSamplerState:(MTLResourceID)sampler atIndex:(NSUInteger)index { _arguments.setSampler(uint32_t(sampler._impl), index); }
- (void)setResource:(MTLResourceID)resource atBufferIndex:(NSUInteger)index { logRefusal(@"tables of functions and ray tracing in an argument table"); }

@end
