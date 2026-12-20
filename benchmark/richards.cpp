// Port of Chromium Octane's Richards. See workloads/Richards-LICENSE.
#include "cpp_benchmarks.h"

#include <array>
#include <stdexcept>

namespace benchmark_cpp
{
    namespace
    {
        enum TaskId
        {
            Idle,
            Worker,
            HandlerA,
            HandlerB,
            DeviceA,
            DeviceB
        };
        enum class PacketKind
        {
            Device,
            Work
        };
        enum State : unsigned
        {
            Running = 0,
            Runnable = 1,
            Suspended = 2,
            Held = 4,
            SuspendedRunnable = Suspended | Runnable
        };

        struct Packet
        {
            Packet *link;
            TaskId target;
            PacketKind kind;
            size_t index = 0;
            std::array<int, 4> data{};

            Packet *append_to(Packet *queue)
            {
                link = nullptr;
                if(queue == nullptr)
                    return this;
                Packet *tail = queue;
                while(tail->link != nullptr)
                    tail = tail->link;
                tail->link = this;
                return queue;
            }
        };

        struct TaskControlBlock;
        struct Task
        {
            virtual TaskControlBlock *run(Packet *packet) = 0;
            virtual ~Task() = default;
        };

        struct TaskControlBlock
        {
            TaskControlBlock *link = nullptr;
            TaskId id = Idle;
            int priority = 0;
            Packet *queue = nullptr;
            Task *task = nullptr;
            unsigned state = Suspended;

            TaskControlBlock *run()
            {
                Packet *packet = nullptr;
                if(state == SuspendedRunnable)
                {
                    packet = queue;
                    queue = packet->link;
                    state = queue == nullptr ? Running : Runnable;
                }
                return task->run(packet);
            }

            TaskControlBlock *enqueue(TaskControlBlock *current, Packet *packet)
            {
                if(queue == nullptr)
                {
                    queue = packet;
                    state |= Runnable;
                    if(priority > current->priority)
                        return this;
                }
                else
                    queue = packet->append_to(queue);
                return current;
            }
        };

        struct Scheduler
        {
            std::array<TaskControlBlock, 6> blocks{};
            TaskControlBlock *head = nullptr;
            TaskControlBlock *current = nullptr;
            int queued_count = 0;
            int held_count = 0;

            TaskControlBlock &add(TaskId id, int priority, Packet *queue,
                                  Task &task)
            {
                auto &block = blocks[id];
                block = {
                    head,     id,
                    priority, queue,
                    &task,    queue == nullptr ? Suspended : SuspendedRunnable};
                head = &block;
                return block;
            }

            void schedule()
            {
                current = head;
                while(current != nullptr)
                {
                    if((current->state & Held) || current->state == Suspended)
                        current = current->link;
                    else
                        current = current->run();
                }
            }

            TaskControlBlock *release(TaskId id)
            {
                auto &block = blocks[id];
                block.state &= ~Held;
                return block.priority > current->priority ? &block : current;
            }

            TaskControlBlock *hold()
            {
                ++held_count;
                current->state |= Held;
                return current->link;
            }

            TaskControlBlock *suspend()
            {
                current->state |= Suspended;
                return current;
            }

            TaskControlBlock *queue(Packet *packet)
            {
                auto &block = blocks[packet->target];
                ++queued_count;
                packet->link = nullptr;
                packet->target = current->id;
                return block.enqueue(current, packet);
            }
        };

        struct IdleTask final : Task
        {
            Scheduler &scheduler;
            int64_t count;
            unsigned seed = 1;

            IdleTask(Scheduler &scheduler_, int64_t count_)
                : scheduler(scheduler_), count(count_)
            {
            }

            TaskControlBlock *run(Packet *) override
            {
                if(--count == 0)
                    return scheduler.hold();
                if(seed & 1)
                {
                    seed = (seed >> 1) ^ 0xD008;
                    return scheduler.release(DeviceB);
                }
                seed >>= 1;
                return scheduler.release(DeviceA);
            }
        };

        struct DeviceTask final : Task
        {
            Scheduler &scheduler;
            Packet *pending = nullptr;

            explicit DeviceTask(Scheduler &scheduler_) : scheduler(scheduler_)
            {
            }

            TaskControlBlock *run(Packet *packet) override
            {
                if(packet != nullptr)
                {
                    pending = packet;
                    return scheduler.hold();
                }
                packet = pending;
                if(packet == nullptr)
                    return scheduler.suspend();
                pending = nullptr;
                return scheduler.queue(packet);
            }
        };

        struct WorkerTask final : Task
        {
            Scheduler &scheduler;
            TaskId target = HandlerA;
            int letter = 0;

            explicit WorkerTask(Scheduler &scheduler_) : scheduler(scheduler_)
            {
            }

            TaskControlBlock *run(Packet *packet) override
            {
                if(packet == nullptr)
                    return scheduler.suspend();
                target = target == HandlerA ? HandlerB : HandlerA;
                packet->target = target;
                packet->index = 0;
                for(int &value: packet->data)
                {
                    if(++letter > 26)
                        letter = 1;
                    value = letter;
                }
                return scheduler.queue(packet);
            }
        };

        struct HandlerTask final : Task
        {
            Scheduler &scheduler;
            Packet *work = nullptr;
            Packet *devices = nullptr;

            explicit HandlerTask(Scheduler &scheduler_) : scheduler(scheduler_)
            {
            }

            TaskControlBlock *run(Packet *packet) override
            {
                if(packet != nullptr)
                {
                    if(packet->kind == PacketKind::Work)
                        work = packet->append_to(work);
                    else
                        devices = packet->append_to(devices);
                }
                if(work != nullptr)
                {
                    if(work->index == work->data.size())
                    {
                        packet = work;
                        work = work->link;
                        return scheduler.queue(packet);
                    }
                    if(devices != nullptr)
                    {
                        Packet *device = devices;
                        devices = device->link;
                        device->index =
                            static_cast<size_t>(work->data[work->index++]);
                        return scheduler.queue(device);
                    }
                }
                return scheduler.suspend();
            }
        };
    }  // namespace

    int64_t richards_run(int64_t count)
    {
        Scheduler scheduler;
        IdleTask idle(scheduler, count);
        WorkerTask worker(scheduler);
        HandlerTask handler_a(scheduler), handler_b(scheduler);
        DeviceTask device_a(scheduler), device_b(scheduler);
        Packet work[] = {{nullptr, Worker, PacketKind::Work},
                         {&work[0], Worker, PacketKind::Work}};
        Packet queue_a[] = {{nullptr, DeviceA, PacketKind::Device},
                            {&queue_a[0], DeviceA, PacketKind::Device},
                            {&queue_a[1], DeviceA, PacketKind::Device}};
        Packet queue_b[] = {{nullptr, DeviceB, PacketKind::Device},
                            {&queue_b[0], DeviceB, PacketKind::Device},
                            {&queue_b[1], DeviceB, PacketKind::Device}};
        scheduler.add(Idle, 0, nullptr, idle).state = Running;
        scheduler.add(Worker, 1000, &work[1], worker);
        scheduler.add(HandlerA, 2000, &queue_a[2], handler_a);
        scheduler.add(HandlerB, 3000, &queue_b[2], handler_b);
        scheduler.add(DeviceA, 4000, nullptr, device_a);
        scheduler.add(DeviceB, 5000, nullptr, device_b);
        scheduler.schedule();
        if(scheduler.held_count != 928 || scheduler.queued_count != 2322)
            throw std::runtime_error("unexpected Richards counters");
        return 0;
    }
}  // namespace benchmark_cpp
