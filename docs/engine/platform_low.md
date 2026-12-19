# Слои Platform и Low (`src/engine/platform/`, `src/engine/low/`)

Платформенный слой (окно ОС и ввод) и низкоуровневая графическая обёртка поверх NRI (D3D12).

---

## `src/engine/platform/Window.hpp`

**Назначение:** Абстрактный интерфейс окна ОС, размеров клиентской области, управления курсором и доступа к `InputState`.  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `WindowSize` — `{ std::uint32_t width; std::uint32_t height; }` с `bool operator==(const WindowSize&) const = default`.
- `Window` — абстрактный базовый класс окна.

### Класс `Window`

- `virtual ~Window() = default` — виртуальный деструктор.
- `virtual bool PollEvents() = 0` — сбрасывает покадровые флаги ввода и обрабатывает накопленные сообщения ОС; возвращает `false`, если окно должно закрыться.
- `virtual void WaitForEvents() = 0` — блокируется до прихода нового события ОС (используется при свёрнутом/нулевом окне).
- `virtual void RequestClose() = 0` — запрашивает закрытие окна на следующем `PollEvents()`.
- `virtual WindowSize ClientSize() const = 0` — возвращает текущие размеры клиентской области в пикселях (`{0, 0}` при минимизации).
- `virtual bool IsInactive() const = 0` — возвращает состояние потери фокуса по `WM_KILLFOCUS` и `WM_SETFOCUS`. Скрытое окно headless начинает работу без ожидания фокуса.
- `virtual void* NativeHandle() const = 0` — возвращает платформенный дескриптор окна (`HWND` на Win32).
- `virtual const InputState& Input() const = 0` — возвращает константную ссылку на состояние ввода текущего кадра.
- `virtual void SetCursorLocked(bool locked) = 0` — включает или выключает захват и скрытие курсора внутри окна.
- `virtual bool IsCursorLocked() const = 0` — возвращает состояние флага захвата курсора.
- `virtual void InjectKeyInput(Key /*key*/, bool /*down*/, bool /*isRepeat*/ = false)` — опциональная детерминированная инъекция нажатий/отпусканий клавиш напрямую в `InputState` (используется MCP-сервером).
- `virtual void InjectMouseInput(const SyntheticMouseEvent& /*event*/)` — опциональная инъекция синтетических событий мыши (всегда объявлена для сохранения ABI).

### Свободные функции

- `GCK_ENGINE_API std::unique_ptr<Window> CreatePlatformWindow(const wchar_t* title)` — создаёт экземпляр платформенного окна с заголовком `title`.

---

## `src/engine/platform/Win32Window.cpp`

**Назначение:** Win32-реализация `Window` (полноэкранное окно `WS_POPUP` без рамки, Per-Monitor DPI V2, `WM_INPUT` Raw Input мыши, захват курсора).  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует `CreatePlatformWindow(const wchar_t* title)` (включает `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` и создаёт `Win32Window`).
- `(anon) void ThrowWin32Error(const char* operation)` — выбрасывает `std::system_error` по коду `GetLastError()`.
- `(anon) std::optional<Key> TranslateVirtualKey(WPARAM wParam) noexcept` — преобразует виртуальный код клавиши Win32 в `gck::Key`.
- `(anon) class Win32Window final : public Window` — реализация окна с классом `L"GameCreationKit.Window"`, регистрацией Raw Input для мыши и методами:
  - `void ApplyCursorLock(bool active) noexcept` — ограничивает курсор через `ClipCursor`, центрирует и скрывает/показывает через `ShowCursor`.
  - `void HandleRawMouseInput(LPARAM lParam) noexcept` — читает `RAWINPUT` (`RIM_TYPEMOUSE`) при активном фокусе окна и добавляет относительную дельту в `InputState`.
  - `static LRESULT CALLBACK HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)` — оконная процедура, обрабатывающая клавиатуру, мышь, фокус (`WM_SETFOCUS`/`WM_KILLFOCUS`), смену DPI (`WM_DPICHANGED`), закрытие (`WM_CLOSE`) и смену дисплея (`WM_DISPLAYCHANGE`).

---

## `src/engine/low/NriUnique.hpp`

**Назначение:** Лёгкие RAII-обёртки с нулевыми накладными расходами для объектов NRI (`nri::Buffer`, `nri::Texture`, `nri::Descriptor` и др.).  
**Пространство имён:** `gck`, `gck::detail`  
**Ключевые типы / макросы:**
- `NriUnique<T, DestroyFn>` — некопируемый, перемещаемый владеющий указатель на объект NRI.
- Псевдонимы: `NriBuffer`, `NriTexture`, `NriDescriptor`, `NriDescriptorPool`, `NriPipeline`, `NriPipelineLayout`, `NriCommandAllocator`, `NriCommandBuffer`, `NriFence`, `NriQueryPool`.

### Функции уничтожения (`gck::detail`)

- `inline void DestroyNriBuffer(const nri::CoreInterface& core, nri::Buffer* p) noexcept`
- `inline void DestroyNriTexture(const nri::CoreInterface& core, nri::Texture* p) noexcept`
- `inline void DestroyNriDescriptor(const nri::CoreInterface& core, nri::Descriptor* p) noexcept`
- `inline void DestroyNriDescriptorPool(const nri::CoreInterface& core, nri::DescriptorPool* p) noexcept`
- `inline void DestroyNriPipeline(const nri::CoreInterface& core, nri::Pipeline* p) noexcept`
- `inline void DestroyNriPipelineLayout(const nri::CoreInterface& core, nri::PipelineLayout* p) noexcept`
- `inline void DestroyNriCommandAllocator(const nri::CoreInterface& core, nri::CommandAllocator* p) noexcept`
- `inline void DestroyNriCommandBuffer(const nri::CoreInterface& core, nri::CommandBuffer* p) noexcept`
- `inline void DestroyNriFence(const nri::CoreInterface& core, nri::Fence* p) noexcept`
- `inline void DestroyNriQueryPool(const nri::CoreInterface& core, nri::QueryPool* p) noexcept`
  *(Десять inline-адаптеров для передачи указателя на соответствующую функцию `core.Destroy*` в шаблон `NriUnique`.)*

### Шаблон класса `NriUnique<T, DestroyFn>`

- `NriUnique() noexcept = default` — создаёт пустую обёртку.
- `NriUnique(const nri::CoreInterface& core, T* ptr) noexcept` — принимает владение объектом `ptr` с интерфейсом уничтожения `core`.
- `~NriUnique()` — освобождает ресурс вызовом `Reset()`.
- `void Reset() noexcept` — уничтожает текущий ресурс (если есть) и обнуляет указатель.
- `void Reset(const nri::CoreInterface& core, T* ptr) noexcept` — освобождает прежний ресурс и принимает владение новым `ptr`.
- `T*& Out(const nri::CoreInterface& core) noexcept` — сбрасывает текущий ресурс, сохраняет `core` и возвращает `T*&` для передачи в функции создания NRI `Create*`.
- `T* Release() noexcept` — передаёт владение наружу без уничтожения ресурса.
- `T* Get() const noexcept`, `T& operator*() const noexcept`, `T* operator->() const noexcept`, `explicit operator bool() const noexcept` — доступ к хранимому указателю и проверка на ненулевой указатель.

---

## `src/engine/low/GpuContext.hpp`

**Назначение:** Низкоуровневый GPU-контекст поверх NRI (D3D12), управляющий устройством, очередью, swapchain, пакетной загрузкой ресурсов, таймстампами и захватом кадра (MCP).  
**Пространство имён:** `gck`  
**Ключевые типы / макросы:**
- `TextureUploadSlice` — описание загрузки 2D-среза/мипа текстуры через staging-буфер (поддерживает несжатые форматы и 4×4 BCn через опциональный `std::uint32_t rowCount = 0`, автоматически вычисляемый по `nriGetFormatProps` при значении `0`).
- `BufferUploadSlice` — описание загрузки региона GPU-буфера с барьерами `before`/`after`.
- `FramePixels` — `{ const std::uint8_t* rgba; std::uint32_t width; std::uint32_t height; std::uint32_t rowPitch; }` (объявлен безусловно для стабильности ABI).
- `#ifdef GCK_ENABLE_MCP`: `GpuPassTiming` (`{ const char* name; float durationMs; }`), `GpuResolvedProfileFrame` (`InvalidTag`, `profileTag`, `gpuFrameMs`, `hasGpuFrameMs`, `hasPassTimings`, `std::span<const GpuPassTiming> passes`), `GpuRenderCpuTimings` (`prePassMs`, `drawOverlayMs`, `recordAndSubmitMs`, `presentWaitMs`).
- `GpuContext` — PIMPL-класс контекста (`FramesInFlight = 2`, `DepthFormat = nri::Format::D32_SFLOAT`, `PrePassCommands`, `DrawCommands`, при `GCK_ENABLE_MCP` также `InvalidGpuProfilePass`).

### Свободные функции

- `GCK_ENGINE_API void CheckNri(nri::Result result, const char* operation)` — проверяет `nri::Result` и выбрасывает `std::runtime_error` с описанием `operation` при ошибке.
- `constexpr std::uint64_t AlignUp(std::uint64_t value, std::uint64_t alignment) noexcept` — выравнивает `value` вверх до кратности `alignment`.

### Класс `GpuContext`

- `GCK_ENGINE_API static std::unique_ptr<GpuContext> Create(const Window& window)` — создаёт и инициализирует D3D12-устройство, командные аллокаторы/буферы, staging и пул GPU-таймстампов.
- `GCK_ENGINE_API ~GpuContext()` — дожидается завершения очереди и освобождает все NRI-ресурсы и swapchain.
- `GCK_ENGINE_API const nri::CoreInterface& Core() const noexcept` — возвращает базовый интерфейс NRI.
- `GCK_ENGINE_API const nri::HelperInterface& Helper() const noexcept` — возвращает вспомогательный интерфейс NRI.
- `GCK_ENGINE_API nri::Device& Device() const noexcept` — возвращает устройство NRI.
- `GCK_ENGINE_API nri::Queue& GraphicsQueue() const noexcept` — возвращает графическую очередь.
- `GCK_ENGINE_API std::uint32_t FrameSlot() const noexcept` — возвращает индекс текущего слота кадра (`0` или `1`).
- `GCK_ENGINE_API std::uint64_t FrameIndex() const noexcept` — возвращает монотонный глобальный номер кадра.
- `GCK_ENGINE_API float LastGpuFrameTimeMs() const noexcept` — возвращает измеренную аппаратную длительность GPU-кадра в мс.
- `GCK_ENGINE_API nri::Format ColorFormat() const noexcept` — возвращает формат цветового буфера swapchain.
- `GCK_ENGINE_API void EnsureSwapChain(WindowSize size)` — создаёт или пересоздаёт swapchain при изменении ненулевого размера окна.
- `GCK_ENGINE_API void WaitIdle() const` — синхронизирует CPU до полного простоя графической очереди.
- `GCK_ENGINE_API void UploadResources(std::span<const TextureUploadSlice> textures, std::span<const BufferUploadSlice> buffers)` — пакетно загружает текстуры (несжатые `RGBA8`/`R8` и блочно-сжатые `BC1`/`BC4`/`BC5`/`BC7` с выравниванием row pitch ≥ 256 Б, slice offset ≥ 512 Б, выравниванием D3D12 `TextureRegionDesc` по размеру блока и дедупликацией барьеров между мипами) и буферы асинхронно через персистентно замапленный кольцевой staging-буфер (16 МБ) и пул командных аллокаторов/буферов с освобождением по `uploadFence` без простоя CPU (для партий свыше 16 МБ создаётся временный overflow-буфер, освобождаемый асинхронно по fence).
- `GCK_ENGINE_API void ExecuteImmediate(const std::function<void(nri::CommandBuffer&)>& record)` — записывает, отправляет и синхронно дожидается выполнения произвольных команд через слот пула загрузки.
- `GCK_ENGINE_API void CopyBufferRegion(nri::Buffer& dst, std::uint64_t dstOffset, const nri::Buffer& src, std::uint64_t srcOffset, std::uint64_t size, nri::AccessStage srcBefore, nri::AccessStage dstAfter)` — асинхронно копирует участок между GPU-буферами с барьерами перехода состояний через пул командных аллокаторов загрузки (FIFO-порядок на общей графической очереди).
- `GCK_ENGINE_API void RenderAndPresent(WindowSize size, const DrawCommands& draw, const PrePassCommands& prePass = {}, bool clearColor = true)` — обновляет swapchain (включая обработку `OUT_OF_DATE` и защиту от нулевых размеров), ждёт освобождения слота кадра, освобождает отложенные ресурсы прошлых кадров, читает GPU-таймстамп, записывает `prePass` + `draw` и вызывает `QueuePresent`.
- `GCK_ENGINE_API void DeferRelease(NriBuffer&& buffer)` / `DeferRelease(NriTexture&&)` / `DeferRelease(NriDescriptor&&)` / `DeferRelease(NriPipeline&&)` — откладывает уничтожение NRI-ресурсов до завершения `FramesInFlight` последующих кадров без вызова `WaitIdle()`.
- `GCK_ENGINE_API void CaptureFrame(std::stop_token stop, const std::function<void(const FramePixels&)>& readPixels)` — запрашивает readback следующего кадра swapchain, дожидается готовности по fence (до 2 с) и передаёт отображённый буфер пикселей в `readPixels` (при выключенном `GCK_ENABLE_MCP` ничего не делает).
- `#ifdef GCK_ENABLE_MCP`:
  - `GCK_ENGINE_API void SetGpuProfiling(bool enabled, bool recordPasses)` / `GCK_ENGINE_API bool IsGpuPassProfilingEnabled() const noexcept` — включает/выключает замеры CPU-фаз рендера и лениво создаваемый пул timestamp-запросов для пошагового GPU-профилирования (`MaxGpuProfilePasses = 64` на кадр).
  - `GCK_ENGINE_API std::uint32_t BeginGpuProfilePass(nri::CommandBuffer& commands, const char* name) noexcept` / `GCK_ENGINE_API void EndGpuProfilePass(nri::CommandBuffer& commands, std::uint32_t passIndex) noexcept` — открывает/закрывает GPU timestamp-область на активном `commandBuffer` (вложенные области автоматически вычитаются из родительской для получения исключительного времени).
  - `GCK_ENGINE_API void SetNextFrameProfileTag(std::uint64_t tag) noexcept` / `GCK_ENGINE_API GpuResolvedProfileFrame LastResolvedProfileFrame() const noexcept` / `GCK_ENGINE_API GpuRenderCpuTimings LastRenderCpuTimings() const noexcept` — привязка тэга кадра к GPU-результатам (с учётом латентности `FramesInFlight`) и чтение CPU-разбивки `RenderAndPresent`.
  - `GCK_ENGINE_API void FlushGpuProfileTimings(const std::function<void(const GpuResolvedProfileFrame&)>& onResolved)` — выполняет `WaitIdle()` по завершении профилирования и выдаёт в хронологическом порядке оставшиеся в полёте кадры.

---

## `src/engine/low/GpuContext.cpp`

**Назначение:** Реализация `GpuContext` и `CheckNri` поверх NRI D3D12 (чистый PIMPL с `NriUnique`, triple-buffered DXGI Flip Model swapchain, `FramesInFlight = 2`, отложенным освобождением ресурсов, GPU Timestamp Queries, staging-загрузкой и MCP readback).  
**Пространство имён:** `gck`

### Реализуемые сущности и ключевые внутренние функции

- Реализует `CheckNri` и все публичные методы `GpuContext`.
- `struct GpuContext::Impl`:
  - Конструктор `Impl(const Window& win)` — создаёт D3D12-устройство (с `enableNRIValidation` в debug-сборке), получает интерфейсы и графическую очередь, создаёт `NriUnique`-ресурсы кадров, начальный пул слотов загрузки (`InitialUploadCommandSlots = 4`, до `MaxUploadCommandSlots = 16`), `uploadFence`, отложенные очереди удаления и readback-буфер таймстампов.
  - `void CreateTargets(WindowSize size)` / `void DestroyTargets()` — управление triple-buffered `nri::SwapChain` (`VSYNC`, `BT709_G22_8BIT`) и `COLOR_ATTACHMENT` view.
  - `UploadCommandSlot& CreateUploadCommandSlot()`, `void EnsureUploadRingBuffer()`, `void ReclaimCompletedUploads(std::uint64_t completedFence) noexcept`, `UploadCommandSlot& AcquireUploadCommandSlot()`, `UploadRingReservation ReserveUploadRingSlice(...)`, `void CommitUploadRingSlice(...)`, `std::uint64_t SubmitUploadCommandSlot(...)` — управление персистентно замапленным 16-мегабайтным кольцевым `HOST_UPLOAD` staging-буфером, асинхронным освобождением диапазонов и overflow-буферов по `uploadFence`, ожиданием только при исчерпании кольца или всех 16 слотов командных аллокаторов.
  - `void CollectRetired(std::uint64_t completedFence)` — уничтожает отложенные NRI-ресурсы после завершения соответствующих кадров GPU.
  - `void RecordFrame(nri::CommandBuffer& commandBuffer, std::uint32_t imageIndex, const DrawCommands& draw, const PrePassCommands& prePass, bool clearColor)` — записывает `prePass`, барьеры `PRESENT ↔ COLOR_ATTACHMENT`, основной проход `draw` (при `GCK_ENABLE_MCP` оборачивает `draw` в GPU-область `"UI"` и при активном профилировании замеряет CPU-длительности `prePass`/`draw`), MCP-захват и GPU timestamp queries (кадра и проходов).
  - `#ifdef GCK_ENABLE_MCP` `void EnsurePassTimestampResources()`, `std::uint32_t BeginGpuProfilePass(...) noexcept`, `void EndGpuProfilePass(...) noexcept`, `void ResolveFrameSlotTimings(std::uint32_t slot) noexcept` — ленивый пул timestamp-запросов проходов, стек вложенных областей (`MaxGpuProfileDepth = 16`), расчёт исключительных длительностей и объединение одноимённых проходов в пределах кадра без кучных аллокаций.
  - `#ifdef GCK_ENABLE_MCP` `void RecordCapture(nri::CommandBuffer& commandBuffer, nri::TextureBarrierDesc& colorBarrier)` — переводит swapchain-текстуру в `COPY_SOURCE` и записывает `CmdReadbackTextureToBuffer` в `HOST_READBACK` буфер.
