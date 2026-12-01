import type { Clock } from "../../src/core/lifecycle";

export class ManualClock implements Clock {
    private readonly alarms = new Map<number, { at: number; callback: () => void }>();
    private current = 0;
    private serial = 0;

    /** Schedules a callback relative to the current virtual time. */
    set(delayMs: number, callback: () => void): number {
        const id = ++this.serial;
        this.alarms.set(id, { at: this.current + delayMs, callback });
        return id;
    }

    /** Removes a pending virtual callback. */
    clear(id: number): void {
        this.alarms.delete(id);
    }

    /** Advances time while firing alarms at their exact deadlines. */
    advance(delayMs: number): void {
        const end = this.current + delayMs;
        while (true) {
            const next = [...this.alarms.entries()].filter(([, alarm]) => alarm.at <= end)
                .sort(([, a], [, b]) => a.at - b.at)[0];
            if (!next) break;
            const [id, alarm] = next;
            this.current = alarm.at;
            this.alarms.delete(id);
            alarm.callback();
        }
        this.current = end;
    }

    /** Reports the remaining virtual alarms. */
    get count(): number {
        return this.alarms.size;
    }
}
