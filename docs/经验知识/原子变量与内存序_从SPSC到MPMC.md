# 原子变量与内存序：从 SPSC 到 MPMC

状态：**讨论稿 v1（2026-11-30）**——第 1~4 节已定稿（qmlscrcpy SPSC 实锚验证；3.4 false sharing、4.2~4.3 MPSC 号牌与 bool vs sequence 辩论均已定稿），第 5~7 节为讨论框架，随讨论迭代。

一句话：原子性保证"这一下不可分割"，内存序保证"这一下之前发生的事别人必须看得见"；无锁队列就是把这两个工具组合成**槽位所有权**的转移——SPSC 是所有权不打架，MPSC 是所有权开始竞争，MPMC 是用 per-slot 序号把竞争变成接力。

实锚：`qmlscrcpy/libs/base/spsc_queue.h`（已上线的视频帧队列 + 音频环形缓冲）、`NebulaRPC` 协程恢复与状态机。

---

## 0. 速查卡

### 0.1 三层正交模型（看任何一行原子代码先拆这三层）

| 层 | 决定什么 | 选项 |
|---|---|---|
| **类型 T** | 装什么 | int / bool / enum / 指针 / 句柄；算术操作（fetch_add 等）只在整型上有 |
| **操作方法** | 什么交互模式 | load（单向读）/ store（单向写）/ fetch_add（计数）/ exchange（抢令牌）/ compare_exchange（条件迁移） |
| **内存序** | 这次交互附带的可见性承诺 | relaxed / release / acquire / acq_rel / seq_cst |

三层互相独立：`fetch_add` 可以配 relaxed 也可以配 acq_rel；`exchange` 的对象可以是 bool、句柄或枚举。

### 0.2 六种内存序

| 内存序 | 一句话语义 | 典型用途 | x86 成本 |
|---|---|---|---|
| `relaxed` | 只保证本变量原子，不管别的变量 | 纯计数、读自己独写的下标 | 免费 |
| `release`（写端） | 锚点之前的所有写，不许重排到锚点之后 | 发布数据后置下标 | 免费（普通 mov） |
| `acquire`（读端） | 读到新值后，对方锚点之前的写全可见 | 读下标后读槽位 | 免费 |
| `acq_rel` | RMW 同时带 acquire+release | exchange/CAS 抢所有权 | 接近免费 |
| `seq_cst` | 全局统一顺序 | 默认；不确定时用它 | store 要 mfence，最贵 |
| `consume` | 残废版 acquire | 别用 | — |

### 0.3 RMW 三兄弟分工

```
fetch_add         人人都能加，不需要做决定      → 计数器
exchange          无条件换，拿回旧值             → 抢令牌（哨兵销毁型）
compare_exchange  值没被别人动过才写             → 状态机迁移 / 无锁更新
```

### 0.4 队列三部曲一句话

| 队列 | 竞争点 | 核心机制 | 用在哪 |
|---|---|---|---|
| SPSC | 0 个（各写各的下标） | acquire/release 划分槽位所有权 | 音视频管线帧队列 |
| MPSC | 1 个（tail 变成竞争点） | 抢下标 + per-slot 完成标记，或链表 CAS | 日志汇聚、事件分发 |
| MPMC | 2 个（head/tail 都竞争） | per-slot sequence 接力棒 | 线程池任务队列 |

---

## 1. 为什么需要内存序

### 1.1 两层重排

代码的书写顺序 ≠ 内存操作的执行顺序，有两层都会偷偷重排：

1. **编译器重排**：优化器为流水线效率调换无依赖的读写（任何平台都发生）
2. **CPU 重排**：乱序执行、写缓冲让 store 慢 load 半拍（架构相关）

### 1.2 观察者视角

单线程下重排看不出来（结果等价）。只有**另一个线程同时在观察内存**时，才可能观察到与书写顺序不一致的世界。所以：

- 内存序是**纯为跨线程观测服务的**，没有并发就没有意义（`Clear()` 全 relaxed 的前提就是"生产者已停"）
- 内存序约束的是**内存读写操作**相对**那一个原子操作**的重排边界，不是"函数内代码的排列顺序"；寄存器里的算术运算不受约束

### 1.3 锚点边界（release/acquire 的准确形状）

```cpp
slots_[tail] = frame;                          // 普通写：不许下移过锚点
tail_.store(next, memory_order_release);       // ← 锚点：release 边界
// ---- 锚点之前的写，不许重排到锚点之后 ----

// ---- 锚点之后的读，不许重排到锚点之前 ----
tail_.load(memory_order_acquire);              // ← 锚点：acquire 边界
读 slots_[head];                               // 普通读：不许上移过锚点
```

**release + acquire 配对 = 发布-订阅**：acquire 读到 release 写的值那一刻，建立 synchronizes-with 因果线——写线程在 release 之前的**所有**写（包括普通变量），读线程在 acquire 之后全可见。这条因果线的正式名字叫 happens-before。

---

## 2. RMW 三兄弟与 CAS

### 2.1 为什么 RMW 特殊

`fetch_add` / `exchange` / `compare_exchange` 是**读-改-写一体**：三步在硬件上不可分割，中间不可能插入别的线程的写。这就是它和"load 完再 store"的本质区别——后者中间有个可被插队的时间窗。

### 2.2 compare_exchange 的语义

```cpp
// "如果当前值还是 expected，换成 desired 并返回 true；
//  否则把当前实际值写回 expected，返回 false"
bool compare_exchange_strong(T& expected, T desired, memory_order order);
```

回答的问题："我基于上次读到的值做了决定，写入前怎么确认中间没人改过？"

实锚（`NebulaRPC/net/tcp_connection.cpp`）——枚举原子变量 + CAS = 无锁状态机：

```cpp
State expected = State::kConnected;
if (state_.compare_exchange_strong(expected, State::kDisconnecting))
    ...  // 抢到"发起断开"的权利
else
    ...  // expected 里是别人的状态：已被断开 / 正在断开
```

### 2.3 strong vs weak

ARM 这类 LL/SC 架构允许 CAS **伪失败**——值明明匹配也报失败。`weak` 允许伪失败（循环里用，ARM 上更便宜），`strong` 屏蔽伪失败（单次判定用）。口诀：**循环里用 weak，单次判定用 strong**。

### 2.4 ABA 问题（CAS 的盲区）

CAS 比的是**值相等**，不是"没人动过"。指针 A→B→A，值回来了但中间发生过事，CAS 照样成功。两个免疫办法：

- **哨兵销毁型令牌**（NebulaRPC 的 `handle.exchange(nullptr, acq_rel)`）：令牌抢一次就销毁，不存在"回到旧值"——exchange 抢令牌模式天然免疫
- 无锁链表这类场景需要版本号 / hazard pointer

---

## 3. SPSC：所有权模型（单生产者单消费者）

### 3.1 设计核心

无锁编程不是处处加原子，而是**用原子把槽位所有权划清楚，让大部分访问变回普通访问**：

```mermaid
graph TD
    P["生产者线程"] --> W["只在 tail 处写槽位"]
    C["消费者线程"] --> R["只在 head 处读槽位"]
    W --> O["同一槽位永远只有一个主人"]
    R --> O
    O --> F["普通读写即可，无需锁"]
```

`head_` 只有消费者写，`tail_` 只有生产者写——**读自己的下标用 relaxed 就够**（不存在别人改它的顺序问题），读**对方的**下标才需要 acquire。

### 3.2 逐行内存序（qmlscrcpy 实锚）

```cpp
// ---- Push（生产者）----
const auto tail = tail_.load(relaxed);        // ① 读自己的下标：relaxed 够
if (next == head_.load(acquire))              // ② 读对方下标：acquire 两层作用
    return false;                             //    a. 满判断依赖对方进度
slots_[tail] = value;                         // ③ 普通写：所有权已划清，裸奔
tail_.store(next, release);                   // ④ 发布点：写完槽位才公布新 tail

// ---- Pop（消费者）----
const auto head = head_.load(relaxed);        // ⑤ 读自己的下标
if (head == tail_.load(acquire))              // ⑥ 订阅：保证槽位已写完整
    return false;
*out = std::move(slots_[head]);               // ⑦ 普通读
head_.store((head+1) & kMask, release);       // ⑧ 宣告"读完了"：槽位可以复用
```

**② 的 acquire 不能降级的真正原因**（不是"保证新鲜度"——内存序从不保证读到最新值）：环形缓冲转一圈回来，这个槽位上一轮被消费者读过；消费者读完后的 `head_.store(release)`（⑧）是它本轮读取的终点。生产者 acquire 读到 head 新值，沿因果线确认"上一轮读取已结束"，现在覆写才不算数据竞争。降级成 relaxed 的后果：消费者还在搬上一周期的旧数据，生产者已开始写同一条槽位。

**④ 的 release 不能降级的后果**：CPU 把 ③ 重排到 ④ 之后，消费者 acquire 读到新 tail，读到半帧/空帧。**x86 上大概率"碰巧没事"（TSO 不允许 store 越过 store），ARM 上必炸**（PICO / 手机 / Apple Silicon 全是 ARM）。

### 3.3 三个工程细节

| 细节 | 原因 | 备选 |
|---|---|---|
| 容量必须 2 的幂 | `Cap-1` 低位全 1（掩码无洞），`&` 才等价 `%`；掩码有洞会把多个下标映射到同一格、跳过其他格。性能上：`&` 1 周期 vs `idiv` 20-40 周期，且 `&` 不依赖编译器优化 | static_assert 编译期强制 |
| 留一格（可用 Cap-1） | `head==tail` 歧义（空 or 满）；留哨兵格使"满"变成可判定的 `tail+1==head` | 单调 64 位计数（write_count/read_count），可用全部容量，判断满/空变成一个减法（Linux kfifo 路线） |
| `Size()` 只能估算 | 两次 acquire load 之间对方可能又动了，拿到的是两个时刻的快照拼接 | 只做统计，禁止做同步判断 |

### 3.4 false sharing：行级串行化税（机制已定，收益待实测）

**物理背景**：L1 与内存之间的搬运单位是 cache line（典型 64 字节）。L1/L2 每核私有（L3 全核共享），同一行在内存、核 A 的 L1、核 B 的 L1 里各有一份副本，硬件靠一致性协议（MESI）保证副本不打架。协议手段**不是"覆盖对方数据"，而是盖作废章**：核 A 写了行内任意字节 → 核 B 手里这一整行被标记作废 → B 下次访问（哪怕读的是 A 没碰的同行另一字节）必须跨核重取整行。一次跨核行转移 40~100+ 周期，L1 命中 ~4 周期，差一个数量级。

**本案现场**：`head_`（8B）与 `tail_`（8B）成员连续排布，挤进同一条 64B 行。乒乓全貌：

```
生产者（核 A）                     消费者（核 B）
store tail_  ────────────────→   核 B 的整行作废（含 head_）
                                 load tail_(acquire) ←── 跨核重取整行
store head_ ←────────────────    store head_：核 A 的整行作废
load head_(acquire) 时重取 ……每帧乒乓
```

"false"的含义：两个变量逻辑上从不共享（各自单写者、互不依赖），共享的是**行**——失效殃及无辜，行级串行化把本可并行的两条线程拖住。`alignas` 不是"因为属于同一个类"才要防——任意被分配器放在隔壁的两个对象（甚至无关的全局变量）都可能假共享；连续排布只是最常见的案发现场。

**正确性层面没有失败模式**：想写必须先拿到整行的独占权，"同时"在硬件层被协议强制串行化——先到者写，后者等独占权再写。没有丢失的写、没有读失败、没有半截值。准确描述是：**正确性永远对，性能税被冤枉征收**（税单开给 head_，只因它恰好跟 tail_ 住一间房）。

| 层 | 谁保证 | 保证什么 | 失败模式 |
|---|---|---|---|
| 正确性 | 硬件一致性协议 + 原子类型 | 原子读拿到真实发生过的值；写永不丢；RMW 三步不可分割 | 不存在 |
| 性能 | 代码的物理布局 | 让行不被无辜作废，减少独占权争夺 | 没优化好 = 慢，但依然对 |

**修法**（独占行，断了乒乓；浪费 56 字节换核间不打架）：

```cpp
alignas(64) std::atomic<std::size_t> head_{0};   // 消费者写
alignas(64) std::atomic<std::size_t> tail_{0};   // 生产者写
```

C++17 用 `std::hardware_destructive_interference_size` 代替硬编码 64。改完：写 tail_ 只作废 tail_ 那条行，head_ 的行在对方核的 L1 里依然有效，读它照样 ~4 周期命中。

**谁最疼**：视频帧队列访问频率 = 帧率（30~120 次/秒），收益可能测不出；**音频环形缓冲是持续付费的现场**——48kHz 意味着每秒四五万次 Write/Read，且批量写相邻采样时生产者写的格与消费者读的格还可能落进同一行。结论：测了再改，这就是与"网上抄的无锁队列"的区别。

**基准方法**：生产者 Push N 个、消费者 Pop 完 N 个，掐总时长；padded / unpadded 两版各跑 10 轮取中位数（单次噪声大于收益）；绑定双核跑（两线程排到同物理核的超线程上共享 L1，收益会失真）。数字回填本节——没收益也是结论，同样写进去。

**底层铁律的雏形**：并行度受限于"必须争抢的物理资源数"。cache line 是第一个撞上的资源；第 5 节 MPMC 同一规律以更大规模重现——RMW（CAS）必须读到最新值才能改，**天生要抢行的独占权**，8 个生产者每次 Push 都在仲裁 tail_ 行，这正是 5.4"高竞争下 CAS 无锁被 mutex 反杀"的硬件根源。

### 3.5 已发现的优化点（待验证）

- **`next_request_id_.fetch_add(1)`（rpc_channel.cpp）**：request_id 只需唯一性（原子性本身保证），无跨变量顺序依赖，可降级为 `fetch_add(1, relaxed)`；同款还有 connector 的 `reconnect_attempt_count_`。x86 上差别小，但"知道哪里能降"是判断力本身

---

## 4. MPSC：竞争点出现（多生产者单消费者）

### 4.1 什么碎了：SPSC 代码在三个生产者下的真实死法

多一个生产者，SPSC 的三个特权就没了：

1. `tail_` 变成**竞争点**——多个生产者同时读写它，`relaxed 读自己下标`的特权消失
2. 槽位所有权**不再天然清晰**——谁写格 5？谁先写完？
3. 最致命：**乱序完成**。A 抢到格 5、B 抢到格 6，B 先写完并公布新 tail——消费者按序去读格 5，**还没写完**

把 SPSC 的 Push 原封不动扔给三个并发生产者（tail_=5），推演一遍：

```
三线程同时 load tail_ = 5
三线程各自独立计算 next = (5+1) & kMask = 6   ← next 是各自栈上的局部变量
三线程全部写 slots_[5]                        → 两条消息被无声覆盖销毁
三线程先后 store tail_ = 6                    → 不是 6/7/8！都算出了同一个 6
```

**两条消息凭空消失，队列账面完全自洽**——不崩、不报错、不丢格子，只丢数据。这种"无声自洽"的故障是并发代码最恶毒的一类。病根：load 和 store 之间存在**可插队的时间窗**（2.1 节埋的伏笔在此引爆）。

### 4.2 解法：号牌制——把"读"和"写"焊成一步

三条路线先摆出来（本节只展开第一条，链表路线留作对照）：

| 路线 | 机制 | 代表 |
|---|---|---|
| **ticket + per-slot 就绪标记** | `fetch_add` 抢下标（保证格不冲突），每格一个原子标志宣布"写完了" | Vyukov bounded MPMC（第 5 节，MPSC 是它的退化版） |
| **链表路线** | 生产者把节点 `next` 写好后，CAS 链尾指针挂接；消费者沿链走 | Vyukov MPSC（侵入式链表）、g3log |
| **退化方案** | 生产者侧一把 mutex 或单条生产者线程前移 | 简单日志桥接，低吞吐够用 |

`fetch_add` 就是那个焊枪：读 5、写 6、领号，三件事硬件级不可分割：

```cpp
// MPSC Push 骨架（ticket 路线）
const std::size_t t = tail_.fetch_add(1, std::memory_order_relaxed);
//     ↑ RMW 对其他 RMW 天然串行：三线程并发，分别领到 5、6、7，绝无重复
//     relaxed 就够：号牌只管"号码唯一"，数据传递全走槽位自己的因果线
//     注意两个视角：号牌是 5/6/7 各一张；tail_ 本身一口气涨到 8
```

号牌制保住了 SPSC 的铁律"同一槽位永远只有一个主人"，只是分配主人的方式从"双方位置错开"换成了"号牌派发"。领号之后 `slots_[t] = value` 又变回普通写。

**但 fetch_add 完成那一刻，旧机制立刻作废**：tail_ 已经显示"前进到 8"，而号牌 5 的格子还没写——tail_ 不再是数据就绪信号，它只是发号记录。SPSC 时代 `tail_.store(release)` 一人干两件事（占格 + 宣布写完），现在占格被 fetch_add 抢走，**"宣布完成"必须另立门户**——每格自带完成标志，进度信号从"全局指针"下放为"每格自报"。这就是 4.1 表格里那句"两个独立原子动作"的完整来历：

```
fetch_add   → 谁拥有这个格？（防冲突）      ← 安全性在这
per-slot 标志 → 这格写完了吗？（防半截读）   ← 可见性在这
```

SPSC 的 release/acquire 因果线没有消失，只是从全局 tail_ 一条，裂变成每格各一条。

### 4.3 bool vs sequence：一场辩论的完整记录

每格完成标志用什么？先立 `atomic<bool>`（直觉方案），再上单调 sequence（Vyukov 方案）。**两版在 MPSC 下都正确**——前提是握手纪律一步不缺：生产者等"空"→写→置"满"；消费者等"满"→读→清"空"。

> 辩论实录：初稿曾断言 bool 有"圈数歧义"（残留 true 分不清哪一圈）。推演后确认该断言在 MPSC 下不成立——单消费者自己清 false，残留 true 不存在；该病在 MPMC（多消费者抢同一 true、无人负责清理）才致命。bool 在 MPSC 的真实短板是**表达力**：一个 false 两种含义，见下表。

**版本 A：bool 版**（能用，靠纪律；等待条件不知道自己在等第几圈）

```cpp
struct Slot { T value; std::atomic<bool> ready{false}; };

bool Push(T value) {   // 多线程并发调用
    const std::size_t t = tail_.fetch_add(1, std::memory_order_relaxed);  // ① 领号牌
    Slot& s = slots_[t & (CapPow2 - 1)];
    while (s.ready.load(std::memory_order_acquire))                       // ② 等上一圈读完
        { /* 自旋：号牌可能领先消费者一整圈 */ }
    s.value = std::move(value);                        // ③ 号牌保证此格此圈只有我 → 普通写
    s.ready.store(true, std::memory_order_release);    // ④ 宣布完成
    return true;
}

bool Pop(T& out) {     // 仅单消费者线程
    Slot& s = slots_[head_ & (CapPow2 - 1)];
    if (!s.ready.load(std::memory_order_acquire))      // ⑤ false = 没写完（也可能没人领这张号）
        return false;
    out = std::move(s.value);
    s.ready.store(false, std::memory_order_release);   // ⑥ 清标志 → 格子可复用
    ++head_;
    return true;
}
```

**版本 B：sequence 版**（同一副骨架，信号从 1 bit 换成单调数；第 5 节 Vyukov 的直系前身）

```cpp
struct Slot { T value; std::atomic<std::size_t> seq; };   // 构造时 slot[i].seq = i

bool Push(T value) {
    const std::size_t t = tail_.fetch_add(1, std::memory_order_relaxed);  // ① 领号牌
    Slot& s = slots_[t & (CapPow2 - 1)];
    while (s.seq.load(std::memory_order_acquire) != t)                    // ② 等我的圈
        { /* seq==t 或由消费者 ⑥ 写出：t-Cap+Cap = t */ }
    s.value = std::move(value);                        // ③ 普通写
    s.seq.store(t + 1, std::memory_order_release);     // ④ 交给消费者
    return true;
}

bool Pop(T& out) {
    const std::size_t h = head_;
    Slot& s = slots_[h & (CapPow2 - 1)];
    if (s.seq.load(std::memory_order_acquire) == h + 1) {  // ⑤ 精确匹配：本圈写完，正是给我的
        out = std::move(s.value);
        s.seq.store(h + CapPow2, std::memory_order_release);  // ⑥ 交给下一圈生产者
        ++head_;
        return true;
    }
    // seq == h：号牌已发但还没写完（在途）；此时 h == tail_.load() 可断定"真空闲"
    return false;
}
```

**三处差异对照**：

| | A（bool） | B（sequence） |
|---|---|---|
| 生产者 ② 的等待条件 | `ready==true`，不知道在等第几圈 | `seq != t`，等的就是我的圈号 |
| 消费者 ⑤ 的判定 | 一个 false，两种含义（在途/真没号） | `seq==h+1` 精确匹配，每个状态一个专属数字 |
| 状态迁移 | 置 true → 清 false（回绕，读者归零） | t → t+1 → t+Cap（只进不退，接力棒不回头） |

**sequence 的药方你其实见过三次**——给状态打圈号（版本），让"回到旧值"在数学上不可能：

| 病 | 药 |
|---|---|
| `head==tail` 分不清空/满 → 留一格 | 单调 64 位计数（3.3 备选列） |
| ABA：值回来了但中间发生过事（2.4） | 版本号 |
| bool 的 false 二义性 | 单调 sequence |

**课后题（第 5 节入口）**：把版本 A 的 Pop 复制成两份并发跑——两个消费者同时看到 `ready==true` 会发生什么？谁来清 false？再套到版本 B 上：`seq==h+1` 为什么天然防住双人读？想通即自行推导出 Vyukov 必须用 sequence + head CAS。

### 4.4 无界与背压

MPSC 常见形态是**无界链表队列**（每条消息一个节点，malloc）。代价：生产速度 > 消费速度时内存无上限——NebulaRPC 背压笔记里"四个无上限资源点"的分析在这里原样适用。所以服务端常用形态是：MPSC 无界收消息 + 容量闸门（超过阈值拒收/丢弃/断连）。

---

## 5. MPMC：接力棒模型（多生产者多消费者）

> 本节为讨论框架，随讨论迭代。

### 5.1Vyukov 有界队列的核心：per-slot sequence

数组每格挂一个原子 `sequence` 计数器，当**接力棒**用：

```
sequence == pos        → 空格，等待生产者 pos 写入
sequence == pos + 1    → 已写满，等待消费者 pos 取走
sequence == pos + Cap  → 已取走，等待下一圈的生产者
```

### 5.2 算法骨架

```mermaid
graph TD
    P["生产者"] --> P1["tail.load 读位置"]
    P1 --> P2["看格子的 sequence 是不是轮到我了"]
    P2 --> P3["CAS tail 位置加一，抢下标"]
    P3 --> P4["写槽位"]
    P4 --> P5["store sequence 置为 pos 加一，接力棒交给消费者"]
    C["消费者"] --> C1["head.load 读位置"]
    C1 --> C2["看格子的 sequence 是不是写好了"]
    C2 --> C3["CAS head 位置加一，抢读取权"]
    C3 --> C4["读槽位"]
    C4 --> C5["store sequence 置为 pos 加 Cap，接力棒交回生产者"]
```

逐行内存序与 SPSC 的对应关系（讨论点）：抢下标 CAS 用 acq_rel（既是 acquire 看清竞争、又是 release 宣告我抢到了）、读槽位前的 sequence acquire、写完的 sequence release——**SPSC 的两条 release/acquire 因果线在这里变成了"格子到格子"的接力**。

### 5.3 与链表路线（Michael-Scott）的分岔

| | 有界数组（Vyukov） | 无界链表（Michael-Scott） |
|---|---|---|
| 内存 | 预分配，零分配 | 每节点 malloc/free |
| 背压 | 天然有界 | 无界，需外置闸门 |
| ABA | 天然免疫（sequence 单调递增，不复用旧值） | 经典 ABA 高危区，要 hazard pointer / 版本号 |
| 适用 | 线程池、任务队列 | 消息条数不可预估的汇聚点 |

### 5.4 成本对照

| 方案 | 无竞争单操作 | 竞争时 | 公平性 |
|---|---|---|---|
| mutex | 一次原子 CAS + 慢路径 | 休眠等待，无 CPU 空转 | 有排队 |
| SPSC | 2~3 个原子操作，x86 上 release/acquire 免费 | 无竞争点（各写各的） | FIFO |
| MPSC/MPMC (CAS) | 同上 + 一次 CAS | **CAS 失败重试自旋**，烧 CPU | Vyukov 不保证 FIFO 公平（谁抢到谁先） |

结论：无锁不是"更快"三个字，是**把等待从"休眠"换成"自旋"**——短临界区+多核空闲时赢，长临界区/单核/高竞争时反而输。选型判据：竞争度 × 临界区长短 × 实时性要求。音视频帧队列选 SPSC 正是因为"两条固定线程、格子短平快、丢帧比等待好"。

---

## 6. 面试追问清单

1. seq_cst 和 acquire/release 差在哪？→ acq/rel 只约束这一对变量的因果线；seq_cst 要求全局总顺序。反例 IRIW：两个读者对两个写者的顺序观察相反，acq/rel 允许，seq_cst 不允许
2. x86 上是不是不用管内存序？→ 不行。TSO 只保证 store 不上移过 store、load 不下移过 load，**store→load 重排允许**（写缓冲）；编译器重排在任何平台都发生
3. 为什么留一格？→ head==tail 歧义；备选是单调 64 位计数
4. relaxed 什么时候能替代 acquire？→ 数据不跨线程传递且无槽位复用问题时。万能问法："谁还在和我并发？"
5. CAS 的 strong/weak？→ 伪失败（LL/SC 架构），循环用 weak、单次用 strong
6. ABA 是什么、怎么防？→ 值相等 ≠ 没人动过；哨兵销毁型令牌 / 版本号 / hazard pointer
7. 无锁一定比锁快吗？→ 不是。自旋 vs 休眠的取舍，见 5.4
8. MPSC 为什么不能沿用 SPSC 的 Push 写法？→ load 与 store 之间有可插队时间窗：N 个生产者全读到同一个 tail、全写同一格、store 同一个值——消息无声消失且账面自洽。修法是 RMW（fetch_add/CAS）把读改写焊成一步，见 4.1
9. per-slot 完成标志用 bool 还是 sequence？→ MPSC 下都对（纪律换正确性）；bool 的 false 二义性伤表达力（在途/真空难区分），MPMC 下 bool 直接致命（多消费者抢同一 true、无人清理）；sequence 的单调数让每个状态有专属值，药方同"留一格/版本号"——给状态打圈号，见 4.3

## 7. 讨论记录

- 2026-11-30：v1 初稿。已讨论：三层正交模型、2 的幂原理（掩码无洞）、留一格歧义、SPSC 逐行内存序、false sharing 完整机制（MESI 作废-重取、行级独占权串行化、正确性/性能分层、"并行度受限于争抢的物理资源数"铁律雏形，定稿于 3.4）
- 2026-11-30：第 4 节定稿。MPSC 号牌制完整推演：SPSC Push 在三生产者下的无声死法（都算出 next=6、同写格 5）→ fetch_add 焊死读写时间窗 → "抢下标/宣布完成"两动作拆分 → bool vs sequence 辩论（含一次勘误：bool 的"圈数歧义"在 MPSC 不成立，短板是 false 二义伤表达力，MPMC 下才致命；辩论实录与两份对照代码定稿于 4.3）。待讨论：课后题（双消费者下 bool 死法）、Vyukov sequence 逐行推演、false sharing 基准实测回填
