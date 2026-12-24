#include "ui/video_rhi_renderer.h"

#include "ui/video_item.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QQuickWindow>
#include <QSGRendererInterface>

#include <atomic>

namespace
{

// 4 个顶点铺满 NDC：位置 (x,y) + 纹理坐标 (u,v)
const float kQuadVertices[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,
     1.0f, -1.0f, 1.0f, 1.0f,
    -1.0f,  1.0f, 0.0f, 0.0f,
     1.0f,  1.0f, 1.0f, 0.0f,
};
constexpr int kVertexStride = 4 * static_cast<int>(sizeof(float));

} // namespace

namespace
{
std::atomic<int> g_created{0};                                                                  // 累计创建了几个渲染器
std::atomic<int> g_alive{0};                                                                    // 当前活着几个
std::atomic<int> g_inits{0};                                                                    // initialize 被调了几次
}

VideoRhiRenderer::VideoRhiRenderer(VideoItem *item)
    : item_(item)
{
    qInfo() << "[rhi] 渲染器创建 累计" << ++g_created << "活着" << ++g_alive;
}

VideoRhiRenderer::~VideoRhiRenderer()
{
    ReleaseResources();
    qInfo() << "[rhi] 渲染器销毁 活着" << --g_alive;
}

// 从 exe 旁边的 shaders/ 目录读 QSB（qsb.exe 编译产物，构建时拷过去）
bool VideoRhiRenderer::EnsureShaders()
{
    if (shaders_ready_)
    {
        return true;
    }

    const QString base = QCoreApplication::applicationDirPath() + QStringLiteral("/shaders/");
    QFile vert(base + QStringLiteral("quad.vert.qsb"));
    QFile frag(base + QStringLiteral("nv12.frag.qsb"));
    if (!vert.open(QIODevice::ReadOnly))
    {
        qWarning() << "[rhi] 打不开顶点着色器" << vert.fileName();
        return false;
    }
    if (!frag.open(QIODevice::ReadOnly))
    {
        qWarning() << "[rhi] 打不开片段着色器" << frag.fileName();
        return false;
    }
    vertex_shader_ = QShader::fromSerialized(vert.readAll());
    fragment_shader_ = QShader::fromSerialized(frag.readAll());
    if (!vertex_shader_.isValid() || !fragment_shader_.isValid())
    {
        qWarning() << "[rhi] 着色器反序列化失败";
        return false;
    }
    shaders_ready_ = true;
    return true;
}

// 首次初始化：拿到 RHI、建采样器和顶点缓冲（纹理等尺寸确定后在 render 里建）
// 【架构】线程：渲染线程（Qt 会重复调，靠成员判空保证只做一次）｜输入：QRhiCommandBuffer
// 输出：采样器 + 顶点缓冲 + 转色器初始化；顺手把 RHI 的 D3D12 设备交给画布｜同步：无
void VideoRhiRenderer::initialize(QRhiCommandBuffer *cb)
{
    if (rhi_ != nullptr && sampler_ != nullptr && vertex_buffer_ != nullptr)
    {
        return;                                                                                 // Qt 会重复调 initialize，这里只做一次
    }
    rhi_ = rhi();
    if (rhi_ == nullptr)
    {
        qWarning() << "[rhi] 没有 RHI 实例";
        return;
    }
    qInfo() << "[rhi] 后端" << rhi_->backendName() << "initialize 第" << ++g_inits << "次";

    sampler_ = rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    if (!sampler_->create())
    {
        qWarning() << "[rhi] 采样器创建失败";
    }

    vertex_buffer_ = rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(kQuadVertices));
    if (!vertex_buffer_->create())
    {
        qWarning() << "[rhi] 顶点缓冲创建失败";
        return;
    }
    QRhiResourceUpdateBatch *batch = rhi_->nextResourceUpdateBatch();
    batch->uploadStaticBuffer(vertex_buffer_, kQuadVertices);
    cb->resourceUpdate(batch);

    // 把 Qt 的 D3D12 设备转交给画布，解码器之后从这里取（见 docs/03-视频与解码/零拷贝架构.md）
    if (item_ != nullptr && item_->window() != nullptr)
    {
        QSGRendererInterface *iface = item_->window()->rendererInterface();
        if (iface != nullptr)
        {
            void *device = iface->getResource(item_->window(), QSGRendererInterface::DeviceResource);
            void *queue = iface->getResource(item_->window(), QSGRendererInterface::CommandQueueResource);
            qInfo() << "[rhi] 原生句柄 设备" << device << "队列" << queue;
            item_->ProvideDevice(device);
            // 转色也要用同一个设备，早点建好，少一次首帧卡顿
            QString convert_error;
            if (!convert_.Initialize(device, &convert_error))
            {
                qWarning() << "[rhi] 转色初始化失败" << convert_error;
            }
        }
    }
}

// 按帧尺寸建/重建两张平面纹理，以及绑定和管线
bool VideoRhiRenderer::EnsurePipeline(const QSize &size)
{
    const QSize uv_size((size.width() + 1) / 2, (size.height() + 1) / 2);
    if (pipeline_ready_ && texture_y_ != nullptr && texture_y_->pixelSize() == size)
    {
        return true;
    }

    if (!EnsureShaders() || rhi_ == nullptr || sampler_ == nullptr)
    {
        return false;
    }

    delete pipeline_;
    pipeline_ = nullptr;
    delete bindings_;
    bindings_ = nullptr;
    delete texture_y_;
    texture_y_ = nullptr;
    delete texture_uv_;
    texture_uv_ = nullptr;
    delete rgba_pipeline_;
    rgba_pipeline_ = nullptr;
    delete rgba_bindings_;
    rgba_bindings_ = nullptr;
    delete rgba_texture_;
    rgba_texture_ = nullptr;
    convert_.Release();

    texture_y_ = rhi_->newTexture(QRhiTexture::R8, size);
    texture_uv_ = rhi_->newTexture(QRhiTexture::RG8, uv_size);
    if (!texture_y_->create() || !texture_uv_->create())
    {
        qWarning() << "[rhi] 平面纹理创建失败" << size;
        return false;
    }

    bindings_ = rhi_->newShaderResourceBindings();
    bindings_->setBindings({
        QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, texture_y_, sampler_),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, texture_uv_, sampler_),
    });
    if (!bindings_->create())
    {
        qWarning() << "[rhi] 资源绑定创建失败";
        return false;
    }

    pipeline_ = rhi_->newGraphicsPipeline();
    pipeline_->setShaderStages({
        {QRhiShaderStage::Vertex, vertex_shader_},
        {QRhiShaderStage::Fragment, fragment_shader_},
    });

    QRhiVertexInputLayout layout;
    layout.setBindings({{kVertexStride}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},
        {0, 1, QRhiVertexInputAttribute::Float2, 2 * static_cast<int>(sizeof(float))},
    });
    pipeline_->setVertexInputLayout(layout);
    pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);                                // 4 个顶点要按三角带解释，默认 Triangles 只画 1 个
    pipeline_->setShaderResourceBindings(bindings_);
    pipeline_->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    pipeline_->setSampleCount(renderTarget()->sampleCount());
    if (!pipeline_->create())
    {
        qWarning() << "[rhi] 管线创建失败";
        return false;
    }

    pipeline_ready_ = true;
    qInfo() << "[rhi] 管线就绪" << size;
    return true;
}

void VideoRhiRenderer::ReleaseResources()
{
    delete pipeline_;
    pipeline_ = nullptr;
    delete bindings_;
    bindings_ = nullptr;
    delete texture_y_;
    texture_y_ = nullptr;
    delete texture_uv_;
    texture_uv_ = nullptr;
    delete rgba_pipeline_;
    rgba_pipeline_ = nullptr;
    delete rgba_bindings_;
    rgba_bindings_ = nullptr;
    delete rgba_texture_;
    rgba_texture_ = nullptr;
    convert_.Release();
    delete vertex_buffer_;
    vertex_buffer_ = nullptr;
    delete sampler_;
    sampler_ = nullptr;
}

// Qt 在 GUI 线程调：只做内存拷贝和状态记录，不碰 GPU
// 【架构】线程：GUI 线程（参数是 QQuickRhiItem*，QQuickItem 只能在这条线程碰）
// 输入：画布取走的最新一帧——零拷贝时只有 32 字节结构体，CPU 路径是 NV12 两平面
// 输出：native_frame_ 或 plane_y_/plane_uv_｜同步：靠 Qt 保证 synchronize 先于 render
void VideoRhiRenderer::synchronize(QQuickRhiItem *item)
{
    item_ = static_cast<VideoItem *>(item);
    if (item_ == nullptr)
    {
        return;
    }

    // 断开连接时画布会请求清场：先把手里这帧放掉，别让解码器先走一步（那会 use-after-free）
    if (item_->TakeDropHeldFrame())
    {
        native_frame_ = qsc::stream::Frame();
        has_frame_ = false;
    }

    item_->BeginSyncPass();
    trace_.reset();
    const qint64 pass_start_us = item_->SyncStartUs();
    item_->SetPassArriveUs(0);
    item_->SetPassSyncUs(pass_start_us);

    FrameTracePtr trace;
    qint64 arrive_us = 0;
    const qsc::stream::Frame frame = item_->TakePendingFrame(&trace, &arrive_us);
    if (!frame.IsValid())
    {
        return;
    }
    item_->MarkTaken();                                                                         // 记一笔"取走"：窗口不可见时这帧画不出来，不能算成丢帧
    if (trace)
    {
        trace->taken_us = item_->ClockUs();
    }

    // 两条路径对称：硬解只搬结构体（像素留显存），软解逐行搬两个平面
    if (frame.HasNative())
    {
        SyncNativeFrame(frame);
    }
    else
    {
        SyncSoftwareFrame(frame);
    }

    item_->EndSyncPass(pass_start_us, arrive_us, trace);
    trace_ = trace;                                                                             // 不赋值的话 render 那边拿不到这笔记录，逐帧追踪会整个断掉
}

// 硬解路径的同步：32 字节结构体搬过去就行，像素还在显存里
void VideoRhiRenderer::SyncNativeFrame(const qsc::stream::Frame &frame)
{
    native_frame_ = frame;
    frame_has_native_ = true;
    frame_size_ = frame.Size();
    has_frame_ = true;
}

// 软解路径的同步：Y/UV 逐行拷成紧凑缓冲（去掉行填充），像素得靠上传
void VideoRhiRenderer::SyncSoftwareFrame(const qsc::stream::Frame &frame)
{
    frame_has_native_ = false;
    native_frame_ = qsc::stream::Frame();                                                       // 从硬解切软解时把上一张纹理放掉

    const QSize size = frame.Size();
    const int chroma_height = (size.height() + 1) / 2;
    plane_y_.resize(size.width() * size.height());
    plane_uv_.resize(size.width() * chroma_height);
    for (int row = 0; row < size.height(); ++row)
    {
        memcpy(plane_y_.data() + row * size.width(), frame.Y() + row * frame.StrideY(), size.width());
    }
    for (int chroma_row = 0; chroma_row < chroma_height; ++chroma_row)
    {
        memcpy(plane_uv_.data() + chroma_row * size.width(), frame.U() + chroma_row * frame.StrideU(), size.width());
    }

    frame_size_ = size;
    has_frame_ = true;
}

// 每帧的绘制入口：零拷贝走 RenderNativeFrame，软解走 CPU 两平面路径
// 【架构】线程：渲染线程｜输入：native_frame_（NV12 纹理）或 plane_*_（CPU 平面）
// 输出：画进 Qt 的画布纹理（RGBA8）｜同步：零拷贝路径的 fence 在 RenderNativeFrame 里等，这里不额外同步
void VideoRhiRenderer::render(QRhiCommandBuffer *cb)
{
    if (item_ == nullptr || !has_frame_)
    {
        item_->MarkNoFramePass();
        return;
    }

    // 两条路径对称：解码纹理已经在显存就直接转色 + 画，否则先把 CPU 平面传上去
    item_->MarkRenderPass();
    if (frame_has_native_)
    {
        RenderNativeFrame(cb);
        return;
    }
    RenderSoftwareFrame(cb);
}

// 软解那一趟：上传 Y/UV 两平面，再用 nv12 管线画到画布
// 【架构】线程：渲染线程｜输入：plane_y_ / plane_uv_（CPU 上的紧凑 NV12，synchronize 里拷好）
// 输出：画进 Qt 的画布纹理（RGBA8）｜同步：上传走 resourceUpdate，与后续 beginPass 由 RHI 排序
void VideoRhiRenderer::RenderSoftwareFrame(QRhiCommandBuffer *cb)
{
    if (!EnsurePipeline(frame_size_))
    {
        item_->MarkPipelineFail();
        return;
    }

    const QSize target_size = renderTarget()->pixelSize();
    static QSize last_target;
    if (last_target != target_size)
    {
        qInfo() << "[rhi] 渲染目标尺寸" << target_size;
        last_target = target_size;
    }

    const qint64 draw_start_us = item_->ClockUs();
    // 上传必须发生在 beginPass 之前
    QRhiResourceUpdateBatch *batch = rhi_->nextResourceUpdateBatch();
    const QRhiTextureUploadDescription y_desc(QRhiTextureUploadEntry(
        0, 0, QRhiTextureSubresourceUploadDescription(plane_y_.constData(), plane_y_.size())));
    const QRhiTextureUploadDescription uv_desc(QRhiTextureUploadEntry(
        0, 0, QRhiTextureSubresourceUploadDescription(plane_uv_.constData(), plane_uv_.size())));
    batch->uploadTexture(texture_y_, y_desc);
    batch->uploadTexture(texture_uv_, uv_desc);
    cb->resourceUpdate(batch);
    has_frame_ = false;

    const QRhiCommandBuffer::VertexInput input(vertex_buffer_, 0);
    cb->beginPass(renderTarget(), QColor::fromRgbF(0.0f, 0.0f, 0.0f, 1.0f), {1.0f, 0});
    cb->setGraphicsPipeline(pipeline_);
    cb->setViewport({0, 0, static_cast<float>(target_size.width()), static_cast<float>(target_size.height())});
    cb->setShaderResources(bindings_);
    cb->setVertexInput(0, 1, &input);
    cb->draw(4);
    cb->endPass();

    item_->MarkRenderEnd(draw_start_us, trace_);
    item_->MarkDrawn();
}

// 零拷贝那一趟：先让 GPU 把 NV12 转成 RGBA 写进 RHI 纹理，再走 rgba 管线把它画到画布
// 【架构】线程：渲染线程｜输入：ID3D12Resource（NV12，解码器产出，交过来前已在解码线程等过围栏）
// 输出：rgba_texture_（RGBA8，尺寸 = 渲染目标），再被 rgba 管线采样画进画布
// 同步：转色命令在 D3d12Nv12Convert 自己的队列上，CPU 等它的 fence（约 0.17ms）后才交给 RHI 采样
void VideoRhiRenderer::RenderNativeFrame(QRhiCommandBuffer *cb)
{
    const QSize target_size = renderTarget()->pixelSize();
    if (!EnsureRgbaPipeline(target_size))
    {
        item_->MarkPipelineFail();
        return;
    }

    const qint64 draw_start_us = item_->ClockUs();

    // 转色：等解码围栏 → 画进 rgba_texture_ → 等我们的围栏（约 0.1~0.3ms）
    const qsc::stream::NativeTexture &native = native_frame_.Native();
    const quint64 target_object = rgba_texture_->nativeTexture().object;
    QString error;
    if (!convert_.Convert(native.texture, native.subresource, native.fence, native.fence_value,
                          reinterpret_cast<void *>(target_object), target_size.width(), target_size.height(), &error))
    {
        item_->MarkConvertFail();
        static bool convert_warned = false;
        if (!convert_warned)
        {
            convert_warned = true;
            qWarning() << "[rhi] 转色失败" << error;
        }
        return;
    }

    // 音视频偏差：这一帧的 PTS 和"声卡正在播的时间戳"比一比（只测量，不改行为）
    item_->RecordSync(native_frame_.PtsUs());
    has_frame_ = false;
    native_frame_ = qsc::stream::Frame();                                                       // 画完就松掉，别一直占着 DPB

    // 转色耗时交给探针累计（每 2 秒一行，只在 QS_TRACE_FRAMES=1 时打）
    item_->RecordConvert(convert_.LastRecordUs(), convert_.LastWaitUs());

    const QRhiCommandBuffer::VertexInput input(vertex_buffer_, 0);
    cb->beginPass(renderTarget(), QColor::fromRgbF(0.0f, 0.0f, 0.0f, 1.0f), {1.0f, 0});
    cb->setGraphicsPipeline(rgba_pipeline_);
    cb->setViewport({0, 0, static_cast<float>(target_size.width()), static_cast<float>(target_size.height())});
    cb->setShaderResources(rgba_bindings_);
    cb->setVertexInput(0, 1, &input);
    cb->draw(4);
    cb->endPass();

    item_->MarkRenderEnd(draw_start_us, trace_);
    item_->MarkDrawn();
}

// 采样「已转色 RGBA 纹理」的管线。画布尺寸变了要重建纹理和绑定
// 【架构】线程：渲染线程｜输入：rgba_texture_（RGBA8，由 D3d12Nv12Convert 写入）
// 输出：rgba 管线 + 资源绑定 + 与画布同尺寸的纹理｜同步：依赖 Convert 返回时已经等过围栏
bool VideoRhiRenderer::EnsureRgbaPipeline(const QSize &size)
{
    if (rgba_pipeline_ != nullptr && rgba_texture_ != nullptr && rgba_texture_->pixelSize() == size)
    {
        return true;
    }
    if (rhi_ == nullptr || sampler_ == nullptr)
    {
        return false;
    }

    // 着色器只读一次
    if (!rgba_fragment_shader_.isValid())
    {
        QFile frag(QCoreApplication::applicationDirPath() + QStringLiteral("/shaders/rgba.frag.qsb"));
        if (!frag.open(QIODevice::ReadOnly))
        {
            qWarning() << "[rhi] 打不开 rgba 片段着色器" << frag.fileName();
            return false;
        }
        rgba_fragment_shader_ = QShader::fromSerialized(frag.readAll());
        if (!rgba_fragment_shader_.isValid())
        {
            qWarning() << "[rhi] rgba 着色器反序列化失败";
            return false;
        }
    }
    if (!EnsureShaders())
    {
        return false;
    }

    delete rgba_pipeline_;
    rgba_pipeline_ = nullptr;
    delete rgba_bindings_;
    rgba_bindings_ = nullptr;
    delete rgba_texture_;
    rgba_texture_ = nullptr;

    rgba_texture_ = rhi_->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget);
    if (!rgba_texture_->create())
    {
        qWarning() << "[rhi] 转色目标纹理创建失败" << size;
        delete rgba_texture_;
        rgba_texture_ = nullptr;
        return false;
    }

    rgba_bindings_ = rhi_->newShaderResourceBindings();
    rgba_bindings_->setBindings({
        QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, rgba_texture_, sampler_),
    });
    if (!rgba_bindings_->create())
    {
        qWarning() << "[rhi] rgba 资源绑定创建失败";
        return false;
    }

    rgba_pipeline_ = rhi_->newGraphicsPipeline();
    rgba_pipeline_->setShaderStages({
        {QRhiShaderStage::Vertex, vertex_shader_},
        {QRhiShaderStage::Fragment, rgba_fragment_shader_},
    });

    QRhiVertexInputLayout layout;
    layout.setBindings({{kVertexStride}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float2, 0},
        {0, 1, QRhiVertexInputAttribute::Float2, sizeof(float) * 2},
    });
    rgba_pipeline_->setVertexInputLayout(layout);
    rgba_pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    rgba_pipeline_->setShaderResourceBindings(rgba_bindings_);
    rgba_pipeline_->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    rgba_pipeline_->setSampleCount(1);
    if (!rgba_pipeline_->create())
    {
        qWarning() << "[rhi] rgba 管线创建失败";
        return false;
    }

    qInfo() << "[rhi] 零拷贝管线就绪" << size;
    return true;
}
