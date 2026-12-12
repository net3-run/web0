#ifndef WEB0_CLIENT_CONTENT_CLIENT_H_
#define WEB0_CLIENT_CONTENT_CLIENT_H_

#include <string>
#include <string_view>

#include "base/memory/ref_counted_memory.h"
#include "content/public/common/content_client.h"
#include "ui/base/resource/resource_bundle.h"

namespace web0 {

// What //content asks of the embedder from every thread, in the browser
// process as in the others: the strings and the resources behind the ids that
// Blink and //content name.
class ContentClient : public content::ContentClient {
 public:
  ContentClient();
  ContentClient(const ContentClient&) = delete;
  ContentClient& operator=(const ContentClient&) = delete;
  ~ContentClient() override;

  // content::ContentClient:
  void AddAdditionalSchemes(Schemes* schemes) override;
  std::u16string GetLocalizedString(int message_id) override;
  std::string_view GetDataResource(
      int resource_id,
      ui::ResourceScaleFactor scale_factor) override;
  scoped_refptr<base::RefCountedMemory> GetDataResourceBytes(
      int resource_id) override;
  std::string GetDataResourceString(int resource_id) override;
  gfx::Image& GetNativeImageNamed(int resource_id) override;
};

}  // namespace web0

#endif  // WEB0_CLIENT_CONTENT_CLIENT_H_
