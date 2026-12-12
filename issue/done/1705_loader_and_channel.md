# 1705 URL loader 与 host 消息通道基础设施

目标包: embed
目标文件: ./embed/client/loader_support.h, ./embed/client/loader_support.cc, ./embed/client/site_loader.cc, ./embed/client/site_loader.h, ./embed/client/browser/plugin_loader.cc, ./embed/plugin/web0_url.h, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/host_channel.h, ./embed/plugin/host_channel.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/plugin_context.cc, ./embed/client/host/runtime.cc, ./embed/client/host_service_ui.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/BUILD.gn
前置依赖: 1701, 1702

## 一、闭环目标

`app://localhost` 与 `web0:` 两个内存 loader 共用一套 mojo URLLoader 骨架；`web0:` 模块名解析只有 `web0_url.h` 一处；宿主消息的 JSON+base64 编码、解码、大小上限与 channel 校验只有 `host_channel` 一处；`HostServiceUi::SendMessage` 里的 frame/lifecycle/cap 检查下沉到 `Window::SendHostMessage`。两份 `StatusLineOf`/`HeadersOf`/`BytesSource`/`Send`/`Complete`/`Fail`、手写 `JsonStringOf`、`ModuleOf` 一行包装、三处分散的 `kHostMessageByteMax` 检查全部删除。

## 二、核心设计与规范要求

1. `embed/client/loader_support.h/.cc`：
   - `std::string_view StatusLineOf(int status)`、`std::string HeadersOf(int status, std::string_view mime, size_t len)`；
   - `class BytesSource : mojo::DataPipeProducer::DataSource`（现有两份合并，支持 offset/len，site 的 range 用同一份）；
   - `void SendBytes(client, int status, std::string_view mime, scoped_refptr<RefCountedMemory> bytes, bool head)` 与 `void CompleteBytes(...)`；
   - `class MemoryLoader : network::mojom::URLLoader` 的 `FollowRedirect`/`SetPriority`/`Fail`/`Complete` 默认实现，`class MemoryLoaderFactory : SelfDeletingURLLoaderFactory` 的 `CreateLoaderAndStart` 骨架。
   `site_loader.cc` 保留路径解析、range/redirect、`Site::Read`；`plugin_loader.cc` 保留 `web0:` 模块名、内置/插件/策略分支；两者只写 `SendBytes`/`CompleteBytes`。
2. `embed/plugin/web0_url.h`：`std::string ModuleOfUrl(std::string_view url)`，从 `builtin.cc` 的 `BuiltinNameOfUrl` 与 `plugin_loader.cc` 的 `ModuleOf` 合并；`module_loader.cc`、`plugin_loader.cc`、测试都从它取。`BuiltinNameOfUrl` 与 `ModuleOf` 删除。`web0:` 的 scheme/前缀/尾斜杠规则、空名、路径越界、UTF-8 检查只写一次。
3. `embed/plugin/host_channel.h/.cc`：
   - `kHostMessageByteMax`、`kHostMessageInFlightMax` 从 `host_service.h` 移入，`HostService`、`PluginContext`、`Runtime` 只引用这一处。
   - `bool CheckHostMessage(std::string_view channel, size_t bytes, std::string* error)`：超限返回 `RangeError` 文案，channel/bytes 分别检查，文案只写一次。
   - `std::string ScriptOfHostMessage(std::string_view channel, const std::vector<uint8_t>& bytes)`：用 `base::JSONWriter` 写 channel（替换 `host_service_ui.cc:78` 的手写 `JsonStringOf`），`base::Base64Encode` 写 bytes，拼成 `__web0Msg(<channel-json>,"<base64>")`，一次 reserve。
   - `bool DecodeHostMessage(std::string_view channel_json, std::string_view body, std::string* channel, std::vector<uint8_t>* bytes)`：`PluginContext::MsgCallback` 用，空 body 表示 `undefined`。
4. `HostServiceUi::SendMessage` 只做 `Resolve` 到窗口与 `Window::SendHostMessage(channel, bytes)` 的转交；`Window::SendHostMessage` 在客户端检查 `cap() & kCapMsgHost`、`frame->IsRenderFrameLive()`、`LifecycleState::kActive`，再调 `ScriptOfHostMessage` 并 `ExecuteJavaScript`。删除 `HostServiceUi::SendMessage` 里的 `JsonStringOf`、base64、`__web0Msg` 拼装和三段检查。
5. `PluginContext::postHost`、`Runtime::send`、`PluginContext::MsgCallback` 改用 `CheckHostMessage`/`DecodeHostMessage`；`Runtime::send` 与 `PluginContext::postHost` 的 RangeError 文本只来自 `host_channel`；`HostService::SendToPage`/`PostHostMessage` 的入队上限仍由服务检查，但不复制文案。
6. `host_service_ui.cc` 不再 include `plugin/builtin.h`（`kCapMsgHost` 在 1701 已归 `plugin/cap.h`）；`window.h/.cc` 新增 `SendHostMessage` 后，`HostServiceUi` 不再直接碰 `RenderFrameHost`。
7. `BUILD.gn`：`web0_client` 加 `client/loader_support.cc` 与 `plugin/host_channel.cc`；`plugin_host` 加 `plugin/host_channel.cc`（host test 也用它）；`plugin_loader` 的路径按 1704 的新位置更新。
8. 删除清单：`site_loader.cc` 与 `plugin_loader.cc` 各自的 `StatusLineOf`/`HeadersOf`/`BytesSource`/`Send`/`Complete`/`Fail`/loader factory 骨架；`host_service_ui.cc` 的 `JsonStringOf`；`plugin_loader::ModuleOf`；`PluginContext::MsgCallback` 里的 base64/UTF-8 解析；`Runtime::send`/`postHost` 里的上限文本副本。

## 三、测试

- loader：`web0_loader_test`（1709 抽目标）覆盖 GET/HEAD、405、403/404、range、redirect、`web0:` 四种拼写与路径越界；`site_loader` 与 `plugin_loader` 都用同一份 `BytesSource`。
- 消息通道：`web0_plugin_host_test` 的 `MsgFixture` 用例改用 `host_channel`；超限 channel/bytes、空 body、非 base64、非 UTF-8 都拒绝；`ScriptOfHostMessage` 对引号/控制字符/反斜杠做 JSON 转义（用 `base::JSONWriter` 的测试向量）。
- 端到端：主脚本 `send(win, "ch", value)` 到页面 `onMsg`；页面 `postHost("ch", value)` 到主脚本 `onHostMsg`；页面无 `msg:host` 时消息被拒绝；frame 未提交/非 active 时消息被丢弃。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/client/site_loader.cc`
- `./embed/client/browser/plugin_loader.cc`
- `./embed/client/host_service_ui.cc`
- `./embed/plugin/plugin_context.cc`
- `./engine/src/mojo/public/cpp/system/data_pipe_producer.h`
- `./engine/src/services/network/public/mojom/url_loader.mojom`

## 五、验收标准与执行命令

- 两个 loader 只保留业务分支，mojo/HTTP 骨架共用 `client/loader_support`；`ModuleOfUrl` 是唯一模块名解析。
- 消息编码/解码/上限集中在 `plugin/host_channel`；`HostServiceUi::SendMessage` 不再包含 frame 检查与 JSON 拼装。
- `JsonStringOf`、`ModuleOf`、两份 loader 骨架、三处上限文本删除。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录

- 核验成立：`site_loader.cc` 与 `plugin_loader.cc` 的 `StatusLineOf`、`HeadersOf`、`BytesSource`、`Send`、`Complete`、`Fail` 与 `SelfDeletingURLLoaderFactory` 骨架逐段重复；`ModuleOf` 只是 `BuiltinNameOfUrl(url.spec())` 的一行包装；`host_service_ui.cc:78` 是手写 JSON 转义，`SendMessage` 在 UI 侧做 frame/lifecycle/cap 检查。
- 核验成立：`kHostMessageByteMax`/`kHostMessageInFlightMax` 在 `host_service.h:249/252`，`Runtime::send`、`PluginContext::postHost`、`HostService::SendToPage/PostHostMessage` 各自检查并复制文案。
- 改写：审计建议用 `base::JSONWriter` 替换 `JsonStringOf`；JSONWriter 会把字符串写成带引号的 JSON，正好能直接拼进脚本，本卡按这个用法写，不再保留手写转义。
- 删改：审计把 `SendMessage` 的检查叫“下沉到 Window::SendHostMessage”，本卡同时把 `__web0Msg` 脚本拼装放到 `host_channel`，避免 Window 里再出现一份 base64/JSON。
