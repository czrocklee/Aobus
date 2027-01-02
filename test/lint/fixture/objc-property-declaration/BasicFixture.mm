// SPDX-License-Identifier: MIT

__attribute__((objc_root_class))
@interface AobusPropertyFixture
// POSITIVE
@property (nonatomic) int ItemCount;
@property (nonatomic) int rowCount; // NEGATIVE
@end
