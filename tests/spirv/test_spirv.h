#pragma once

#include "../test_common.h"

namespace dxbc_spv::tests::spirv {

void testSpirvNonUniform();
void testSpirvCbvStorageClass();
void testSpirvCbvCountLimit();
void testSpirvSampleLodAfterDiscard();

void runTests() {
  RUN_TEST(testSpirvNonUniform);
  RUN_TEST(testSpirvCbvStorageClass);
  RUN_TEST(testSpirvCbvCountLimit);
  RUN_TEST(testSpirvSampleLodAfterDiscard);
}

}
