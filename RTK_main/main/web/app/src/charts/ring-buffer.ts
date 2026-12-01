// 定长时间序列缓冲；value 可以显式记录数据缺口。
export class RingBuffer<T> {
    private readonly values: T[];
    private next = 0;
    private length = 0;

    /** Allocates a fixed-capacity buffer. */
    constructor(readonly capacity: number) {
        if (!Number.isSafeInteger(capacity) || capacity < 1) throw new RangeError("Invalid ring capacity");
        this.values = new Array<T>(capacity);
    }

    /** Appends one point and evicts the oldest point at capacity. */
    push(value: T): void {
        this.values[this.next] = value;
        this.next = (this.next + 1) % this.capacity;
        this.length = Math.min(this.length + 1, this.capacity);
    }

    /** Returns a snapshot ordered from oldest to newest. */
    snapshot(): readonly T[] {
        const start = (this.next + this.capacity - this.length) % this.capacity;
        return this.values.slice(start, start + this.length)
            .concat(this.values.slice(0, Math.max(0, start + this.length - this.capacity)));
    }

    /** Releases buffered values and starts a new series. */
    clear(): void {
        this.values.length = 0;
        this.values.length = this.capacity;
        this.next = this.length = 0;
    }
}
