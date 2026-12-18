// A kernel that reads `record->colors[i]` from a buffer record, for VulkanSlangBuildRuleTest: the
// vendor compiler linter must find rule V1 and stop the build.

struct Record {
  int width;
  int colors[4];
};

[shader("compute")]
[numthreads(64, 1, 1)]
void record_array_index(uint3 id: SV_DispatchThreadID, uniform uint64_t record_address,
                        uniform int* output) {
  Record* record = (Record*)(record_address);
  output[id.x]   = record->colors[int(id.x) & 3];
}
