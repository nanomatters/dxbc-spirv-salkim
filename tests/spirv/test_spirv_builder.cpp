#include "../../spirv/spirv_builder.h"

#include "../api/test_api_resources.h"
#include "../test_common.h"

namespace dxbc_spv::tests::spirv {

using namespace dxbc_spv::ir;
using namespace dxbc_spv::spirv;

using ResourceTest = Builder (*)();

Builder makeDescriptorTest(ResourceTest test, uint32_t descriptorCount, bool nonUniform) {
  auto builder = test();

  for (auto op : builder) {
    switch (op.getOpCode()) {
      case OpCode::eDclCbv:
      case OpCode::eDclSrv:
      case OpCode::eDclUav:
        op.setOperand(op.getFirstLiteralOperandIndex() + 2u, descriptorCount);
        builder.rewriteOp(op.getDef(), op);
        break;

      case OpCode::eDescriptorLoad:
        op.setFlags(nonUniform ? OpFlags(OpFlag::eNonUniform) : OpFlags());
        builder.rewriteOp(op.getDef(), op);
        break;

      default:
        break;
    }
  }

  return builder;
}


std::vector<uint32_t> buildSpirv(const Builder& builder, const SpirvBuilder::Options& options) {
  BasicResourceMapping mapping;
  SpirvBuilder spirv(builder, mapping, options);
  spirv.buildSpirvBinary();
  return spirv.getSpirvBinary();
}


void testSpirvNonUniform() {
  const ResourceTest tests[] = {
    test_api::test_resources_cbv_indexed_nonuniform,
    test_api::test_resources_srv_indexed_buffer_raw_load,
    test_api::test_resources_srv_indexed_buffer_typed_load,
    test_api::test_resources_uav_indexed_buffer_raw_load,
    test_api::test_resources_uav_indexed_buffer_typed_load,
  };

  for (auto test : tests) {
    for (uint32_t count : { 1u, 2u, 0u }) {
      for (bool nonUniform : { false, true }) {
        for (bool raw : { false, true }) {
          auto builder = makeDescriptorTest(test, count, nonUniform);
          SpirvBuilder::Options options = { };
          options.nvRawAccessChains = raw;
          auto binary = buildSpirv(builder, options);

          bool capability = false;
          bool decoration = false;

          for (size_t i = 5u; i < binary.size(); i += binary[i] >> 16u) {
            auto op = spv::Op(binary[i] & 0xffffu);

            if (op == spv::OpCapability && binary[i + 1u] == spv::CapabilityShaderNonUniform)
              capability = true;
            if (op == spv::OpDecorate && binary[i + 2u] == spv::DecorationNonUniform)
              decoration = true;
          }

          /* A one-descriptor binding still inherits the IR's NonUniform
           * decoration and must declare the capability that it requires. */
          ok(decoration == nonUniform);
          ok(capability == nonUniform);
        }
      }
    }
  }
}


void testSpirvCbvCountLimit() {
  struct Test {
    int32_t limit;
    uint32_t maxSize;
    std::vector<uint32_t> descriptorCounts;
    uint32_t uniformBindings;
  };
  const Test tests[] = {
    { -1, 0u, { 1u, 2u }, 2u },
    {  0, 0u, { 1u, 2u }, 0u },
    {  1, 0u, { 1u, 1u }, 1u },
    {  2, 0u, { 1u, 1u }, 2u },
    {  3, 0u, { 1u, 1u, 1u }, 3u },
    {  2, 0u, { 2u, 1u }, 1u },
    {  3, 0u, { 2u, 1u }, 2u },
    {  3, 0u, { 2u, 2u, 1u }, 2u },
    {  2, 0u, { 3u, 2u }, 1u },
    {  0, 0u, { 0u }, 0u },
    {  1, 0u, { 0u, 1u }, 1u },
    {  1, 0u, { 1u, 0u }, 1u },
    /* Size-demoted bindings must not consume the remaining UBO budget. */
    {  1, 16u, { 1u, 1u }, 1u },
  };

  for (const auto& test : tests) {
    Builder builder;
    auto entryPoint = test_api::setupTestFunction(builder, ShaderStage::ePixel);
    builder.add(Op::Label());

    uint32_t index = 0u;
    for (auto count : test.descriptorCounts) {
      auto size = test.maxSize && !index ? 2u : 1u;
      builder.add(Op::DclCbv(Type(ScalarType::eF32, 4u).addArrayDimension(size),
        entryPoint, 0u, index++, count));
    }
    builder.add(Op::Return());

    SpirvBuilder::Options options = { };
    options.maxCbvCount = test.limit;
    options.maxCbvSize = test.maxSize;
    auto binary = buildSpirv(builder, options);

    uint32_t uniform = 0u, storage = 0u;
    for (size_t i = 5u; i < binary.size(); i += binary[i] >> 16u) {
      if (spv::Op(binary[i] & 0xffffu) == spv::OpVariable) {
        uniform += binary[i + 3u] == spv::StorageClassUniform;
        storage += binary[i + 3u] == spv::StorageClassStorageBuffer;
      }
    }
    ok(uniform == test.uniformBindings);
    ok(uniform + storage == test.descriptorCounts.size());
  }
}


void testSpirvCbvStorageClass() {
  for (uint32_t count : { 1u, 2u, 0u }) {
    for (bool nonUniform : { false, true }) {
      for (bool raw : { false, true }) {
        for (uint32_t limit = 0u; limit < 3u; limit++) {
          auto builder = makeDescriptorTest(test_api::test_resources_cbv_indexed_nonuniform, count, nonUniform);
          SpirvBuilder::Options options = { };
          options.nvRawAccessChains = raw;

          /* Exercise both ways to demote a CBV, as well as the UBO path. */
          if (limit == 1u)
            options.maxCbvCount = 0;
          if (limit == 2u)
            options.maxCbvSize = 16u;

          auto binary = buildSpirv(builder, options);
          auto expected = limit ? spv::StorageClassStorageBuffer : spv::StorageClassUniform;

          std::vector<uint32_t> types(binary[3u]);
          std::vector<spv::StorageClass> storageClasses(binary[3u], spv::StorageClassMax);
          uint32_t accessChains = 0u;
          uint32_t descriptors = 0u;

          for (size_t i = 5u; i < binary.size(); i += binary[i] >> 16u) {
            auto op = spv::Op(binary[i] & 0xffffu);

            if (op == spv::OpTypePointer) {
              storageClasses.at(binary[i + 1u]) = spv::StorageClass(binary[i + 2u]);
            } else if (op == spv::OpVariable) {
              types.at(binary[i + 2u]) = binary[i + 1u];

              auto storage = spv::StorageClass(binary[i + 3u]);
              if (storage == spv::StorageClassUniform || storage == spv::StorageClassStorageBuffer) {
                descriptors++;
                ok(storage == expected);
              }
            } else if (op == spv::OpAccessChain || op == spv::OpInBoundsAccessChain) {
              auto resultType = binary[i + 1u];
              auto baseType = types.at(binary[i + 3u]);
              types.at(binary[i + 2u]) = resultType;
              accessChains++;

              /* The descriptor-array pointer and element pointers must all
               * use the storage class chosen for the variable declaration. */
              ok(storageClasses.at(baseType) == expected);
              ok(storageClasses.at(resultType) == expected);
            }
          }

          ok(descriptors == 1u);
          ok(accessChains == (count == 1u ? 1u : 2u));
        }
      }
    }
  }
}


void testSpirvSampleLodAfterDiscard() {
  for (bool loop : { false, true }) {
    for (bool discard : { false, true }) {
      Builder builder;
      auto entry = test_api::setupTestFunction(builder, ShaderStage::ePixel);
      auto start = builder.add(Op::Label());
      auto zero = builder.makeConstant(0.0f);
      auto index = builder.makeConstant(0u);
      auto cond = builder.makeConstant(false);

      if (loop) {
        auto header = builder.add(Op::Label());
        auto body = builder.add(Op::Label());
        auto merge = builder.add(Op::Label());
        builder.addBefore(header, Op::Branch(header));
        builder.addBefore(body, Op::BranchConditional(cond, body, merge));
        builder.addBefore(merge, Op::Branch(header));
        builder.rewriteOp(header, Op::LabelLoop(merge, body));
        start = merge;
      }

      auto image = [&] (uint32_t slot) {
        auto srv = builder.add(Op::DclSrv(ScalarType::eF32, entry, 0u, slot, 1u, ResourceKind::eImage2D));
        return builder.add(Op::DescriptorLoad(ScalarType::eSrv, srv, index));
      };

      auto sampler = [&] (uint32_t slot) {
        auto decl = builder.add(Op::DclSampler(entry, 0u, slot, 1u));
        return builder.add(Op::DescriptorLoad(ScalarType::eSampler, decl, index));
      };

      auto coord = builder.add(Op::CompositeConstruct(Type(ScalarType::eF32, 2u), zero, zero));
      auto sample = [&] (SsaDef tex, SsaDef smp, SsaDef lod) {
        return builder.add(Op::ImageSample(Type(ScalarType::eF32, 4u),
          tex, smp, SsaDef(), coord, SsaDef(), lod, SsaDef(), SsaDef(), SsaDef(), SsaDef(), SsaDef()));
      };

      auto shared = sampler(0u);
      auto other = sampler(1u);
      auto tex = image(1u);
      auto color = sample(image(0u), shared, zero);
      auto red = builder.add(Op::CompositeExtract(ScalarType::eF32, color, index));
      auto test = builder.add(Op::FLt(ScalarType::eBool, red, zero));

      if (discard) {
        auto kill = builder.add(Op::Label());
        builder.add(Op::Demote());
        auto merge = builder.add(Op::Label());
        builder.rewriteOp(start, Op::LabelSelection(merge));
        builder.addBefore(kill, Op::BranchConditional(test, kill, merge));
        builder.addBefore(merge, Op::Branch(merge));
        start = merge;
      }

      auto branch = builder.add(Op::Label());
      sample(tex, shared, zero);
      sample(tex, other, zero);
      sample(tex, shared, builder.makeConstant(1.0f));
      sample(tex, shared, red);
      auto end = builder.add(Op::Label());
      builder.rewriteOp(start, Op::LabelSelection(end));
      builder.addBefore(branch, Op::BranchConditional(test, branch, end));
      builder.addBefore(end, Op::Branch(end));
      sample(tex, shared, zero);
      builder.add(Op::Return());

      for (bool enabled : { false, true }) {
        SpirvBuilder::Options options = { };
        options.nvSampleLodAfterDiscard = enabled;
        auto binary = buildSpirv(builder, options);

        std::unordered_map<uint32_t, uint32_t> constants;
        std::vector<uint32_t> lods;

        for (size_t i = 5u; i < binary.size(); i += binary[i] >> 16u) {
          auto op = spv::Op(binary[i] & 0xffffu);

          if (op == spv::OpConstant)
            constants[binary[i + 2u]] = binary[i + 3u];
          if (op == spv::OpImageSampleExplicitLod)
            lods.push_back(binary[i + 6u]);
        }

        ok(lods.size() == 6u);
        if (lods.size() != 6u)
          continue;

        ok(constants.at(lods[0]) == 0u);
        ok(constants.at(lods[1]) == (enabled && loop && discard ? 0x80000000u : 0u));
        ok(lods[2] == lods[0]);
        ok(constants.at(lods[3]) == 0x3f800000u);
        ok(!constants.count(lods[4]));
        ok(lods[5] == lods[0]);
      }
    }
  }
}

}
