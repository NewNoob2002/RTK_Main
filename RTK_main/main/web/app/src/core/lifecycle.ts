// 页面作用域集中释放订阅、计时器和观察器。
export interface Clock {
    set(delayMs: number, callback: () => void): number;
    clear(id: number): void;
}

/** Creates an observable clock around the host's timer functions. */
export function createClock(schedule: (callback: () => void, delayMs: number) => number,
    cancel: (id: number) => void): Clock & { readonly count: number } {
    const active = new Set<number>();
    return {
        get count() { return active.size; },
        set(delayMs, callback) {
            const id = schedule(() => { active.delete(id); callback(); }, delayMs);
            active.add(id);
            return id;
        },
        clear(id) {
            active.delete(id);
            cancel(id);
        },
    };
}

export class Lifecycle {
    private readonly cleanups: (() => void)[] = [];
    private disposed = false;

    /** Registers a cleanup, or runs it immediately after disposal. */
    add(cleanup: () => void): void {
        if (this.disposed) cleanup();
        else this.cleanups.push(cleanup);
    }

    /** Registers a disconnectable observer for release on page exit. */
    observe(observer: { disconnect(): void }): void {
        this.add(() => observer.disconnect());
    }

    /** Schedules a callback that is cancelled if the page is left first. */
    delay(clock: Clock, delayMs: number, callback: () => void): void {
        if (this.disposed) return;
        const id = clock.set(delayMs, () => {
            const index = this.cleanups.indexOf(cancel);
            if (index >= 0) this.cleanups.splice(index, 1);
            callback();
        });
        const cancel = () => clock.clear(id);
        this.add(cancel);
    }

    /** Releases all registered resources in reverse acquisition order. */
    dispose(): void {
        if (this.disposed) return;
        this.disposed = true;
        let firstError: unknown;
        let failed = false;
        for (const cleanup of this.cleanups.splice(0).reverse()) {
            try { cleanup(); } catch (error) {
                if (!failed) firstError = error;
                failed = true;
            }
        }
        if (failed) throw firstError;
    }
}
