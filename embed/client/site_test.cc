#include "web0/client/site.h"

#include <stddef.h>

#include <memory>
#include <string>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/memory/ref_counted_memory.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "web0/include/web0_site.h"

namespace web0 {
namespace {

class SiteTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(dir_.CreateUniqueTempDir()); }

  std::unique_ptr<Site> Open() {
    std::string error;
    std::unique_ptr<Site> site = Site::Open(dir_.GetPath(), &error);
    EXPECT_TRUE(site) << error;
    return site;
  }

  base::ScopedTempDir dir_;
};

TEST_F(SiteTest, AHeadNamesTheSizeAndHoldsNoBody) {
  const std::string body(300 * 1024, 'a');
  ASSERT_TRUE(base::WriteFile(dir_.GetPath().AppendASCII("big.bin"), body));
  std::unique_ptr<Site> site = Open();
  ASSERT_TRUE(site);

  SiteAnswer answer = site->Read("/big.bin", 0, 0, true);
  EXPECT_EQ(answer.kind(), WEB0_SITE_FILE);
  EXPECT_EQ(answer.size(), body.size());
  EXPECT_EQ(answer.len(), 0u);
  EXPECT_FALSE(answer.TakeFile().IsValid());
}

TEST_F(SiteTest, ARangeIsTheBytesItNames) {
  const std::string body(300 * 1024, 'a');
  ASSERT_TRUE(base::WriteFile(dir_.GetPath().AppendASCII("big.bin"), body));
  std::unique_ptr<Site> site = Open();
  ASSERT_TRUE(site);

  SiteAnswer answer = site->Read("/big.bin", 10, 4, false);
  EXPECT_EQ(answer.size(), body.size());
  EXPECT_EQ(answer.len(), 4u);
  EXPECT_FALSE(answer.TakeFile().IsValid());
  scoped_refptr<base::RefCountedMemory> bytes = answer.TakeBytes();
  ASSERT_TRUE(bytes);
  EXPECT_EQ(std::string(reinterpret_cast<const char*>(bytes->data()),
                        bytes->size()),
            "aaaa");
}

TEST_F(SiteTest, ALongBodyIsTheOpenFile) {
  const std::string body(300 * 1024, 'a');
  ASSERT_TRUE(base::WriteFile(dir_.GetPath().AppendASCII("big.bin"), body));
  std::unique_ptr<Site> site = Open();
  ASSERT_TRUE(site);

  SiteAnswer answer = site->Read("/big.bin", 0, 0, false);
  EXPECT_EQ(answer.size(), body.size());
  EXPECT_EQ(answer.len(), body.size());
  base::File file = answer.TakeFile();
  ASSERT_TRUE(file.IsValid());
  EXPECT_EQ(file.GetLength(), static_cast<int64_t>(body.size()));
  EXPECT_FALSE(answer.TakeBytes());
}

TEST_F(SiteTest, AShortBodyIsTheBytes) {
  ASSERT_TRUE(
      base::WriteFile(dir_.GetPath().AppendASCII("small.txt"), "hello"));
  std::unique_ptr<Site> site = Open();
  ASSERT_TRUE(site);

  SiteAnswer answer = site->Read("/small.txt", 0, 0, false);
  EXPECT_EQ(answer.size(), 5u);
  EXPECT_EQ(answer.len(), 5u);
  EXPECT_FALSE(answer.TakeFile().IsValid());
  scoped_refptr<base::RefCountedMemory> bytes = answer.TakeBytes();
  ASSERT_TRUE(bytes);
  EXPECT_EQ(std::string(reinterpret_cast<const char*>(bytes->data()),
                        bytes->size()),
            "hello");
}

}  // namespace
}  // namespace web0
