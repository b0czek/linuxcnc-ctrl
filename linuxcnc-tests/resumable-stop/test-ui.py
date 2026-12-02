#!/usr/bin/env python3

import math
import os
import subprocess
import sys
import time

import hal
import linuxcnc


ORIENT_IN_PROGRESS = 2


def fail(message):
    print(message)
    sys.exit(1)


def wait_for(predicate, message, timeout=10.0, poll_interval=0.02):
    start = time.time()
    while time.time() - start < timeout:
        s.poll()
        if predicate():
            return
        time.sleep(poll_interval)
    fail(
        "%s: X=%.6f Z=%.6f vel=%.6f queue=%d task_paused=%s "
        "motion_paused=%s stepping=%s "
        "interp=%d exec=%d"
        % (
            message,
            s.position[0],
            s.position[2],
            s.current_vel,
            s.queue,
            s.task_paused,
            s.paused,
            s.single_stepping,
            s.interp_state,
            s.exec_state,
        )
    )


def wait_complete(message, timeout=10.0):
    if c.wait_complete(timeout) != linuxcnc.RCS_DONE:
        fail(message)
    s.poll()


c = linuxcnc.command()
s = linuxcnc.stat()
e = linuxcnc.error_channel()
comp = hal.component("resumable-stop-test")

wait_for(lambda: s.task_state == linuxcnc.STATE_ESTOP, "LinuxCNC did not initialize")

c.state(linuxcnc.STATE_ESTOP_RESET)
c.state(linuxcnc.STATE_ON)
wait_complete("machine did not turn on")


def open_auto_program(path):
    c.mode(linuxcnc.MODE_AUTO)
    wait_complete("machine did not enter AUTO")
    c.program_open(path)
    wait_complete("%s did not open" % path)


def wait_for_program_complete(expected_x, expected_z=0.0, timeout=15.0):
    wait_for(
        lambda: s.interp_state == linuxcnc.INTERP_IDLE
        and s.exec_state == linuxcnc.EXEC_DONE
        and s.queue == 0
        and math.isclose(s.position[0], expected_x, abs_tol=0.01)
        and math.isclose(s.position[2], expected_z, abs_tol=0.01),
        "program did not complete at expected position",
        timeout=timeout,
    )


def assert_outputs_stopped_after_program():
    if abs(hal.get_value("spindle.0.speed-out")) > 0.001:
        fail("spindle was not stopped by program completion")

    if hal.get_value("iocontrol.0.coolant-flood"):
        fail("flood coolant was not stopped by program completion")


def run_idle_program_stop_rejected_test():
    c.mode(linuxcnc.MODE_AUTO)
    wait_complete("machine did not enter AUTO")

    c.program_stop()
    if c.wait_complete(10.0) != linuxcnc.RCS_ERROR:
        fail("program Stop was not rejected without an active AUTO program")

    s.poll()
    if s.stop_state != linuxcnc.STOP_IDLE:
        fail("rejected program Stop changed Stop state")


def resume_and_wait_for_x_motion(stopped_x):
    c.auto(linuxcnc.AUTO_RESUME)

    saw_restored_spindle = False
    saw_restored_coolant = False
    start = time.time()
    while time.time() - start < 10.0:
        s.poll()
        if hal.get_value("spindle.0.speed-out") > 0.0:
            saw_restored_spindle = True
        if hal.get_value("iocontrol.0.coolant-flood"):
            saw_restored_coolant = True
        if s.position[0] > stopped_x + 0.05:
            break
        time.sleep(0.02)

    if not saw_restored_spindle:
        fail("resume did not restore spindle")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.position[0] > stopped_x + 0.05,
        "program did not resume motion from stopped position",
    )

    return saw_restored_coolant


def run_ordinary_stop_resume_test():
    open_auto_program("test.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.task_mode == linuxcnc.MODE_AUTO
        and s.interp_state != linuxcnc.INTERP_IDLE
        and s.queue > 0
        and s.position[0] > 0.05
        and s.position[0] < 9.0
        and hal.get_value("spindle.0.speed-out") > 0.0
        and hal.get_value("iocontrol.0.coolant-flood"),
        "program did not reach active motion with spindle and coolant on",
    )

    line_before_stop = s.read_line
    queue_before_stop = s.queue

    c.program_stop()
    wait_complete("stop command did not complete")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED state",
    )

    stopped_x = s.position[0]
    stopped_read_line = s.read_line
    stopped_queue = s.queue

    time.sleep(0.25)
    s.poll()

    if abs(s.position[0] - stopped_x) > 0.001:
        fail("position changed while stopped: %.6f -> %.6f" % (stopped_x, s.position[0]))

    if stopped_read_line < line_before_stop:
        fail("read line regressed across stop: %d -> %d" % (line_before_stop, stopped_read_line))

    if stopped_queue <= 0 or stopped_queue > queue_before_stop:
        fail("queue was not preserved across stop: before=%d stopped=%d" % (queue_before_stop, stopped_queue))

    if abs(hal.get_value("spindle.0.speed-out")) > 0.001:
        fail("spindle speed-out was not disabled while stopped")

    if hal.get_value("iocontrol.0.coolant-flood"):
        fail("flood coolant was not disabled while stopped")

    if not resume_and_wait_for_x_motion(stopped_x):
        fail("resume did not restore coolant")

    wait_for_program_complete(10.0)
    assert_outputs_stopped_after_program()


def run_stop_single_step_test():
    open_auto_program("single-step.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)
    wait_for(
        lambda: s.queue > 0
        and s.position[0] > 0.05
        and s.position[0] < 9.0
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "program did not reach active motion before single-step test",
    )

    c.program_stop()
    wait_complete("single-step stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED before single-step",
    )

    stopped_x = s.position[0]
    c.auto(linuxcnc.AUTO_STEP)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.task_paused
        and s.position[0] > stopped_x + 0.05
        and abs(s.current_vel) < 0.001,
        "single-step did not execute one queued motion and pause",
        timeout=15.0,
    )

    stepped_x = s.position[0]
    time.sleep(0.25)
    s.poll()
    if abs(s.position[0] - stepped_x) > 0.001:
        fail("program continued after stop-to-single-step")

    if abs(hal.get_value("spindle.0.speed-out")) < 0.001:
        fail("single-step did not restore spindle")
    if not hal.get_value("iocontrol.0.coolant-flood"):
        fail("single-step did not restore coolant")

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(20.0)
    assert_outputs_stopped_after_program()


def run_inflight_single_step_test():
    open_auto_program("inflight-step.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.queue >= 3
        and s.position[0] > 1.0
        and s.position[0] < 9.0,
        "program did not prequeue later blocks during its first move",
    )

    c.auto(linuxcnc.AUTO_STEP)
    wait_for(
        lambda: s.single_stepping and not s.task_paused and not s.paused,
        "in-flight Single Step did not remain unpaused while armed",
    )
    wait_for(
        lambda: s.task_paused
        and s.paused
        and math.isclose(s.position[0], 10.0, abs_tol=0.01)
        and abs(s.current_vel) < 0.001,
        "in-flight Single Step did not finish the active source block",
        timeout=15.0,
    )

    if s.queue < 3:
        fail("in-flight Single Step did not preserve prequeued later blocks")

    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[0], 10.0, abs_tol=0.001):
        fail("in-flight Single Step advanced into the next source block")

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(40.0, timeout=10.0)


def run_rapid_resume_without_at_speed_test():
    hal.set_p("spindle.0.at-speed", "false")
    open_auto_program("rapid-then-feed.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.task_mode == linuxcnc.MODE_AUTO
        and s.position[0] > 1.0
        and s.position[0] < 70.0
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "program did not enter active rapid with spindle at-speed false",
    )

    c.program_stop()
    wait_complete("rapid stop command did not complete")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not stop during active rapid",
    )

    stopped_x = s.position[0]
    c.auto(linuxcnc.AUTO_RESUME)

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.position[0] > stopped_x + 0.05,
        "rapid resume incorrectly waited for spindle at-speed",
    )

    wait_for(
        lambda: math.isclose(s.position[0], 80.0, abs_tol=0.05)
        and abs(s.current_vel) < 0.001
        and s.queue > 0,
        "rapid did not complete and wait at following feed with at-speed false",
    )

    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[0], 80.0, abs_tol=0.05):
        fail("following feed moved before spindle at-speed became true")

    hal.set_p("spindle.0.at-speed", "true")
    wait_for_program_complete(90.0)
    assert_outputs_stopped_after_program()


def run_stop_while_program_paused_test(restart_with_run):
    open_auto_program("pause.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.interp_state == linuxcnc.INTERP_PAUSED
        and s.task_paused
        and math.isclose(s.position[0], 5.0, abs_tol=0.01),
        "program did not reach M0 pause",
    )

    c.program_stop()
    wait_complete("stop command did not complete from M0 pause")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED from M0 pause",
    )

    if restart_with_run:
        c.auto(linuxcnc.AUTO_RUN, 0)
    else:
        c.auto(linuxcnc.AUTO_RESUME)

    wait_for_program_complete(10.0)


def run_abort_from_empty_stopped_queue_test():
    open_auto_program("pause.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.interp_state == linuxcnc.INTERP_PAUSED
        and s.task_paused
        and math.isclose(s.position[0], 5.0, abs_tol=0.01),
        "program did not reach M0 pause before abort test",
    )

    c.program_stop()
    wait_complete("stop command did not complete from M0 pause before abort")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED from M0 pause before abort",
    )

    c.abort()
    wait_complete("abort command did not complete from empty stopped queue")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and not s.task_paused
        and s.interp_state == linuxcnc.INTERP_IDLE
        and s.exec_state == linuxcnc.EXEC_DONE
        and s.queue == 0,
        "abort did not clear empty STOPPED state",
    )

    open_auto_program("after-abort.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.position[0] > 5.05,
        "motion did not start after aborting empty STOPPED queue",
    )

    wait_for_program_complete(6.0)


def stop_during_sync_motion(program, active_predicate, complete_predicate, message, expected_z):
    open_auto_program(program)

    c.auto(linuxcnc.AUTO_RUN, 0)

    start = time.time()
    while time.time() - start < 15.0:
        s.poll()
        if (
            s.task_mode == linuxcnc.MODE_AUTO
            and hal.get_value("spindle.0.speed-out") > 0.0
            and active_predicate()
        ):
            break
        time.sleep(0.02)
    else:
        err = e.poll()
        fail(
            "%s did not enter synchronized motion: X=%.6f Z=%.6f "
            "interp=%d exec=%d queue=%d spindle=%.3f error=%s"
            % (
                message,
                s.position[0],
                s.position[2],
                s.interp_state,
                s.exec_state,
                s.queue,
                hal.get_value("spindle.0.speed-out"),
                err,
            )
        )

    c.program_stop()
    wait_complete("%s stop command did not complete" % message)

    start = time.time()
    while time.time() - start < 15.0:
        s.poll()
        if s.stop_state == linuxcnc.STOP_STOPPED:
            break
        if not complete_predicate() and s.stop_state == linuxcnc.STOP_STOPPED:
            fail("%s stopped before synchronized motion completed" % message)
        time.sleep(0.02)

    if s.stop_state != linuxcnc.STOP_STOPPED:
        fail("%s did not enter STOPPED state" % message)

    if not complete_predicate():
        fail(
            "%s STOPPED before synchronized motion endpoint/cycle completion: "
            "X=%.6f Z=%.6f"
            % (message, s.position[0], s.position[2])
        )

    if s.position[0] > 0.05:
        fail("%s allowed following X move to start before STOPPED: X=%.6f" % (message, s.position[0]))

    if abs(hal.get_value("spindle.0.speed-out")) > 0.001:
        fail("%s spindle speed-out was not disabled while stopped" % message)

    stopped_x = s.position[0]
    resume_and_wait_for_x_motion(stopped_x)
    wait_for_program_complete(10.0, expected_z=expected_z)
    assert_outputs_stopped_after_program()


def run_threading_stop_resume_test():
    stop_during_sync_motion(
        "thread.ngc",
        lambda: s.position[2] < -0.5 and s.position[2] > -4.5,
        lambda: s.position[2] <= -4.90,
        "G33 threading",
        expected_z=-5.0,
    )


def run_g33_does_not_execute_following_rapid_test():
    open_auto_program("g33-followed-by-rapid.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.position[2] < -0.5 and s.position[2] > -4.5,
        "G33 did not enter synchronized motion before negative Stop test",
        timeout=15.0,
    )
    c.program_stop()
    wait_complete("G33 negative Stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "G33 negative test did not reach STOPPED",
        timeout=15.0,
    )

    if s.position[2] > -4.90:
        fail("G33 negative test stopped before its synchronized move completed")
    if not math.isclose(s.position[0], 10.0, abs_tol=0.05):
        fail(
            "Stop executed the unmarked rapid following G33: X=%.6f"
            % s.position[0]
        )

    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[0], 10.0, abs_tol=0.05):
        fail("unmarked post-G33 rapid moved while stopped")

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(30.0, expected_z=-5.0, timeout=20.0)
    assert_outputs_stopped_after_program()


def run_fperrev_stop_resume_test():
    open_auto_program("fperrev.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.task_mode == linuxcnc.MODE_AUTO
        and s.position[0] > 0.5
        and s.position[0] < 9.0
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "G95 G1 did not enter feed-per-revolution motion",
        timeout=15.0,
    )

    c.program_stop()
    wait_complete("G95 G1 stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not stop during G95 G1 motion",
    )

    stopped_x = s.position[0]
    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[0], stopped_x, abs_tol=0.001):
        fail("G95 G1 moved while stopped")

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.position[0] > stopped_x + 0.05
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "G95 G1 did not resume with the spindle active",
    )

    wait_for_program_complete(10.0)
    assert_outputs_stopped_after_program()


def run_g76_stop_resume_test():
    open_auto_program("g76.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.task_mode == linuxcnc.MODE_AUTO
        and s.position[0] < 9.5
        and s.position[2] < -0.5
        and s.position[2] > -4.5,
        "G76 did not enter its first synchronized pass",
        timeout=15.0,
    )

    c.program_stop()
    wait_complete("G76 stop command did not complete")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not stop after the active G76 threading TC",
        timeout=15.0,
    )

    if s.position[2] > -4.90:
        fail("G76 stopped before its active threading TC completed")

    if not math.isclose(s.position[0], 10.4, abs_tol=0.05):
        fail(
            "G76 did not stop at the first pass clearance: X=%.6f"
            % s.position[0]
        )

    stopped_x = s.position[0]
    stopped_z = s.position[2]
    time.sleep(0.25)
    s.poll()
    if (
        not math.isclose(s.position[0], stopped_x, abs_tol=0.001)
        or not math.isclose(s.position[2], stopped_z, abs_tol=0.001)
    ):
        fail("G76 moved while stopped")

    resume_and_wait_for_x_motion(stopped_x)
    wait_for_program_complete(20.0, expected_z=-5.0)
    assert_outputs_stopped_after_program()


def run_g76_stop_while_waiting_for_index_test():
    subprocess.run(["halcmd", "unlinkp", "encoder_0.phase-Z"], check=True)
    hal.set_p("encoder_0.phase-Z", "false")
    open_auto_program("g76.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: hal.get_value("spindle.0.index-enable")
        and s.position[0] < 9.95
        and math.isclose(s.position[2], 0.0, abs_tol=0.001)
        and abs(s.current_vel) < 0.001,
        "G76 did not arm its first cut while waiting for spindle index",
        timeout=15.0,
    )

    c.program_stop()
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "G76 did not stop with its index-waiting cut preserved",
    )

    # Deliver the delayed index after Stop. The armed cut must remain queued
    # for Resume rather than starting merely because its prerequisite arrived.
    subprocess.run(
        ["halcmd", "net", "spindle-phase-Z", "encoder_0.phase-Z"],
        check=True,
    )

    if not math.isclose(s.position[2], 0.0, abs_tol=0.001):
        fail("G76 started its cut after Stop: Z=%.6f" % s.position[2])

    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[2], 0.0, abs_tol=0.001):
        fail("index-waiting G76 moved while stopped: Z=%.6f" % s.position[2])

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(20.0, expected_z=-5.0, timeout=40.0)
    assert_outputs_stopped_after_program()


def run_tapered_g76_stop_resume_test():
    open_auto_program("g76-tapered.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.task_mode == linuxcnc.MODE_AUTO
        and s.position[0] < 8.6
        and s.position[2] < -0.5
        and s.position[2] > -4.5,
        "tapered G76 did not enter its first synchronized pass",
        timeout=15.0,
    )

    c.program_stop()
    wait_complete("tapered G76 stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not stop after the active tapered G76 pass",
        timeout=15.0,
    )

    if s.position[2] > -4.90:
        fail("tapered G76 stopped before its synchronized cut completed")
    if not math.isclose(s.position[0], 8.4, abs_tol=0.05):
        fail(
            "tapered G76 did not stop at the first pass clearance: X=%.6f Z=%.6f"
            % (s.position[0], s.position[2])
        )

    stopped_x = s.position[0]
    stopped_z = s.position[2]
    time.sleep(0.25)
    s.poll()
    if (
        not math.isclose(s.position[0], stopped_x, abs_tol=0.001)
        or not math.isclose(s.position[2], stopped_z, abs_tol=0.001)
    ):
        fail("tapered G76 moved while stopped")

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(20.0, expected_z=-5.0)
    assert_outputs_stopped_after_program()


def step_g76_approach(expected_approach_x, label="G76"):
    c.auto(linuxcnc.AUTO_STEP)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.task_paused
        and abs(s.current_vel) < 0.001
        and math.isclose(s.position[2], 0.0, abs_tol=0.05)
        and math.isclose(s.position[0], expected_approach_x, abs_tol=0.05),
        "%s Single Step did not stop at the approach endpoint X%.3f"
        % (label, expected_approach_x),
        timeout=20.0,
    )

    stepped_x = s.position[0]
    stepped_z = s.position[2]
    time.sleep(0.25)
    s.poll()
    if (
        not math.isclose(s.position[0], stepped_x, abs_tol=0.001)
        or not math.isclose(s.position[2], stepped_z, abs_tol=0.001)
    ):
        fail("%s advanced into its synchronized cut" % label)


def step_g76_thread_and_clearance(expected_clear_x, label="G76"):
    c.auto(linuxcnc.AUTO_STEP)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.task_paused
        and abs(s.current_vel) < 0.001
        and s.position[2] <= -4.90
        and math.isclose(s.position[0], expected_clear_x, abs_tol=0.05),
        "%s Single Step did not finish the thread and clearance at X%.3f"
        % (label, expected_clear_x),
        timeout=20.0,
    )

    stepped_x = s.position[0]
    stepped_z = s.position[2]
    time.sleep(0.25)
    s.poll()
    if (
        not math.isclose(s.position[0], stepped_x, abs_tol=0.001)
        or not math.isclose(s.position[2], stepped_z, abs_tol=0.001)
    ):
        fail("%s advanced into another pass after the thread Step" % label)


def run_g76_single_step_program(program, expected_steps, label):
    c.mode(linuxcnc.MODE_MDI)
    wait_complete("G76 Single Step setup did not enter MDI")
    c.mdi("G21 G18 G90 G0 X10 Z0")
    wait_complete("G76 Single Step setup did not reach X10 Z0")
    c.spindle(linuxcnc.SPINDLE_FORWARD, 60.0, 0)
    wait_complete("G76 Single Step setup did not start the spindle")

    open_auto_program(program)

    # LinuxCNC's first AUTO_STEP from IDLE primes the program in PAUSED state.
    c.auto(linuxcnc.AUTO_STEP)
    wait_for(
        lambda: s.interp_state == linuxcnc.INTERP_PAUSED and s.task_paused,
        "G76 Single Step did not prime the program",
    )

    for expected_approach, expected_clearance in expected_steps:
        step_g76_approach(expected_approach, label)
        step_g76_thread_and_clearance(expected_clearance, label)

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(20.0, expected_z=-5.0)
    assert_outputs_stopped_after_program()


def run_g76_single_step_test():
    run_g76_single_step_program(
        "g76-step.ngc", ((10.4, 10.4), (10.2, 10.2), (10.0, 10.0)),
        "cylindrical G76",
    )


def run_tapered_g76_single_step_test():
    run_g76_single_step_program(
        "g76-tapered-step.ngc",
        ((10.4, 8.4), (10.2, 8.2), (10.0, 8.0)),
        "tapered-drive G76",
    )


def run_inflight_g76_single_step_test():
    open_auto_program("g76.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.queue > 3
        and s.position[0] < 9.5
        and s.position[2] < -0.5
        and s.position[2] > -4.5,
        "G76 did not prequeue later passes during its first cut",
        timeout=15.0,
    )

    c.auto(linuxcnc.AUTO_STEP)
    wait_for(
        lambda: s.single_stepping and not s.task_paused and not s.paused,
        "in-flight G76 Single Step did not remain unpaused while armed",
    )
    wait_for(
        lambda: s.task_paused
        and s.paused
        and abs(s.current_vel) < 0.001
        and s.position[2] <= -4.90
        and math.isclose(s.position[0], 10.4, abs_tol=0.01),
        "in-flight G76 Single Step did not finish the active thread and clearance",
        timeout=20.0,
    )

    stepped_x = s.position[0]
    stepped_z = s.position[2]
    time.sleep(0.25)
    s.poll()
    if (
        not math.isclose(s.position[0], stepped_x, abs_tol=0.001)
        or not math.isclose(s.position[2], stepped_z, abs_tol=0.001)
    ):
        fail("in-flight G76 Single Step advanced into the next approach")

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(20.0, expected_z=-5.0, timeout=20.0)
    assert_outputs_stopped_after_program()


def run_g76_exit_taper_stop_test(program, expected_clear_x, label):
    open_auto_program(program)
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.position[2] < -0.5
        and s.position[2] > -3.5
        and s.position[0] < 9.5,
        "%s did not enter its first synchronized pass" % label,
        timeout=15.0,
    )
    c.program_stop()
    wait_complete("%s Stop command did not complete" % label)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "%s did not reach STOPPED" % label,
        timeout=15.0,
    )

    if s.position[2] > -4.90 or not math.isclose(
        s.position[0], expected_clear_x, abs_tol=0.05
    ):
        fail(
            "%s did not complete its synchronized exit taper and clearance: "
            "X=%.6f Z=%.6f" % (label, s.position[0], s.position[2])
        )

    c.auto(linuxcnc.AUTO_RESUME)
    wait_for_program_complete(20.0, expected_z=-5.0)
    assert_outputs_stopped_after_program()


def run_cylindrical_g76_exit_taper_stop_test():
    run_g76_exit_taper_stop_test(
        "g76-exit-taper.ngc", 10.4, "cylindrical exit-taper G76"
    )


def run_tapered_g76_exit_taper_stop_test():
    run_g76_exit_taper_stop_test(
        "g76-tapered-exit-taper.ngc", 8.4, "tapered-drive exit-taper G76"
    )


def run_g76_cut_retract_handoff_stress_test():
    # At S60 and P1 the synchronized feed is 1 mm/s. Even the closest
    # trigger remains 20 task cycles before the endpoint, so Python polling
    # reliably submits Stop while the cut is active instead of after retract.
    thresholds = (-0.92, -0.94, -0.96, -0.97, -0.98) * 2

    for attempt, threshold in enumerate(thresholds, 1):
        open_auto_program("g76-handoff.ngc")
        c.auto(linuxcnc.AUTO_RUN, 0)
        wait_for(
            lambda: s.position[2] <= threshold and s.position[0] < 9.5,
            "G76 handoff attempt %d missed the cut/retract boundary" % attempt,
            timeout=10.0,
            poll_interval=0.001,
        )

        c.program_stop()
        wait_complete(
            "G76 handoff attempt %d Stop command did not complete" % attempt
        )
        wait_for(
            lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
            "G76 handoff attempt %d did not reach STOPPED" % attempt,
            timeout=10.0,
            poll_interval=0.001,
        )

        if s.position[2] > -0.99 or not math.isclose(
            s.position[0], 10.01, abs_tol=0.01
        ):
            fail(
                "G76 handoff attempt %d missed complete clearance: "
                "X=%.6f Z=%.6f" % (attempt, s.position[0], s.position[2])
            )

        c.auto(linuxcnc.AUTO_RESUME)
        wait_for_program_complete(20.0, expected_z=-1.0, timeout=10.0)
        assert_outputs_stopped_after_program()


def run_queued_threading_stop_resume_test():
    hal.set_p("spindle.0.at-speed", "false")
    open_auto_program("thread.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.task_mode == linuxcnc.MODE_AUTO
        and s.interp_state != linuxcnc.INTERP_IDLE
        and s.queue > 0
        and math.isclose(s.position[0], 0.0, abs_tol=0.001)
        and math.isclose(s.position[2], 0.0, abs_tol=0.001)
        and abs(s.current_vel) < 0.001
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "G33 did not queue while waiting for spindle at-speed",
    )

    # Let the stationary queue state persist so the G0 before G33 is gone.
    time.sleep(0.25)
    s.poll()
    if s.queue <= 0 or abs(s.current_vel) >= 0.001:
        fail("G33 did not remain queued while spindle at-speed was false")

    c.program_stop()
    wait_complete("queued G33 stop command did not complete")

    # Simulate the delayed prerequisite arriving after Stop. The queued G33
    # must remain inactive and preserved for Resume.
    time.sleep(0.05)
    hal.set_p("spindle.0.at-speed", "true")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not stop with an inactive G33 queued",
    )

    if not math.isclose(s.position[2], 0.0, abs_tol=0.001):
        fail("queued G33 started after Stop: Z=%.6f" % s.position[2])

    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[2], 0.0, abs_tol=0.001):
        fail("queued G33 moved while stopped: Z=%.6f" % s.position[2])

    resume_and_wait_for_x_motion(s.position[0])
    wait_for_program_complete(10.0, expected_z=-5.0)
    assert_outputs_stopped_after_program()


def run_rigid_tap_stop_resume_test():
    saw_downstroke = False

    def active_predicate():
        nonlocal saw_downstroke
        if s.position[2] < -0.5:
            saw_downstroke = True
            return True
        return False

    def complete_predicate():
        return saw_downstroke and s.position[2] >= -0.05

    stop_during_sync_motion(
        "tap.ngc",
        active_predicate,
        complete_predicate,
        "G33.1 rigid tapping",
        expected_z=0.0,
    )


def run_spindle_orientation_stop_test():
    hal.set_p("spindle.0.is-oriented", "false")
    open_auto_program("orient.ngc")

    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: hal.get_value("spindle.0.orient")
        and s.spindle[0]["orient_state"] == ORIENT_IN_PROGRESS,
        "M19 did not start spindle orientation",
    )

    x_before_stop = s.position[0]
    c.program_stop()
    wait_complete("M19 stop command did not complete")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED during M19",
    )

    if hal.get_value("spindle.0.orient"):
        fail("task reported STOPPED while spindle orientation remained active")

    if s.spindle[0]["orient_state"] == ORIENT_IN_PROGRESS:
        fail("task reported STOPPED while spindle orientation was in progress")

    if not math.isclose(s.position[0], x_before_stop, abs_tol=0.001):
        fail("following motion started while stopping M19")

    c.auto(linuxcnc.AUTO_RESUME)

    wait_for(
        lambda: hal.get_value("spindle.0.orient")
        and s.spindle[0]["orient_state"] == ORIENT_IN_PROGRESS,
        "resume did not restore spindle orientation",
    )

    if not math.isclose(
        hal.get_value("spindle.0.orient-angle"), 90.0, abs_tol=0.001
    ):
        fail("resume did not restore the requested spindle orientation angle")

    if hal.get_value("spindle.0.orient-mode") != 1:
        fail("resume did not restore the requested spindle orientation mode")

    time.sleep(0.25)
    s.poll()
    if not math.isclose(s.position[0], x_before_stop, abs_tol=0.001):
        fail("following motion started before spindle orientation completed")

    hal.set_p("spindle.0.is-oriented", "true")

    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.position[0] > x_before_stop + 0.05,
        "program did not continue after spindle orientation completed",
    )

    wait_for_program_complete(20.0, timeout=25.0)


def run_dwell_stop_resume_test():
    open_auto_program("dwell.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.exec_state == linuxcnc.EXEC_WAITING_FOR_DELAY
        and s.delay_left > 2.0,
        "G4 did not enter its dwell",
    )

    c.program_stop()
    wait_complete("G4 stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED during G4",
    )

    stopped_delay = s.delay_left
    time.sleep(0.5)
    s.poll()
    if not math.isclose(s.position[0], 0.0, abs_tol=0.001):
        fail("motion started while G4 was stopped")
    if s.delay_left < stopped_delay - 0.1:
        fail("G4 delay elapsed while stopped")

    c.auto(linuxcnc.AUTO_RESUME)
    time.sleep(0.5)
    s.poll()
    if not math.isclose(s.position[0], 0.0, abs_tol=0.001):
        fail("motion started before the restored G4 delay elapsed")

    wait_for_program_complete(5.0)


def run_multi_spindle_stop_resume_test():
    open_auto_program("multi-spindle.ngc")
    c.spindle(linuxcnc.SPINDLE_FORWARD, 120.0, 0)
    wait_complete("primary spindle command did not complete")
    c.spindle(linuxcnc.SPINDLE_REVERSE, 180.0, 1)
    wait_complete("secondary spindle command did not complete")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.position[0] > 0.05
        and s.position[0] < 9.0
        and s.spindle[0]["direction"] == 1
        and s.spindle[1]["direction"] == -1
        and hal.get_value("spindle.0.on")
        and hal.get_value("spindle.1.on"),
        "both spindles did not remain active during motion",
    )

    c.program_stop()
    wait_complete("multi-spindle stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED with two spindles",
    )
    if hal.get_value("spindle.0.on") or hal.get_value("spindle.1.on"):
        fail("a spindle remained enabled while stopped")

    stopped_x = s.position[0]
    c.auto(linuxcnc.AUTO_RESUME)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.position[0] > stopped_x + 0.05
        and s.spindle[0]["direction"] == 1
        and s.spindle[1]["direction"] == -1
        and hal.get_value("spindle.0.on")
        and hal.get_value("spindle.1.on"),
        "resume did not restore both spindles",
    )

    wait_for_program_complete(10.0)
    if hal.get_value("spindle.0.on") or hal.get_value("spindle.1.on"):
        fail("a spindle remained enabled after program completion")


def run_css_stop_resume_test():
    open_auto_program("css.ngc")
    c.auto(linuxcnc.AUTO_RUN, 0)

    wait_for(
        lambda: s.position[0] < 18.0
        and s.position[0] > 12.0
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "G96 did not enter active CSS motion",
    )
    speed_before_stop = hal.get_value("spindle.0.speed-out")

    c.program_stop()
    wait_complete("G96 stop command did not complete")
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_STOPPED and s.task_paused,
        "task did not enter STOPPED during G96",
    )
    if abs(hal.get_value("spindle.0.speed-out")) > 0.001:
        fail("CSS spindle remained active while stopped")

    stopped_x = s.position[0]
    c.auto(linuxcnc.AUTO_RESUME)
    wait_for(
        lambda: s.stop_state == linuxcnc.STOP_IDLE
        and s.position[0] < stopped_x - 0.05
        and hal.get_value("spindle.0.speed-out") > 0.0,
        "G96 motion did not resume with the spindle active",
    )
    wait_for(
        lambda: hal.get_value("spindle.0.speed-out") > speed_before_stop * 1.02,
        "G96 spindle speed did not continue tracking diameter after Resume",
    )

    wait_for_program_complete(10.0)
    assert_outputs_stopped_after_program()


SCENARIOS = {
    "idle-rejected": run_idle_program_stop_rejected_test,
    "ordinary": run_ordinary_stop_resume_test,
    "single-step": run_stop_single_step_test,
    "inflight-single-step": run_inflight_single_step_test,
    "rapid-no-atspeed": run_rapid_resume_without_at_speed_test,
    "paused-resume": lambda: run_stop_while_program_paused_test(False),
    "paused-run": lambda: run_stop_while_program_paused_test(True),
    "abort-empty": run_abort_from_empty_stopped_queue_test,
    "queued-g33": run_queued_threading_stop_resume_test,
    "g33": run_threading_stop_resume_test,
    "g33-no-following-rapid": run_g33_does_not_execute_following_rapid_test,
    "fperrev": run_fperrev_stop_resume_test,
    "g76": run_g76_stop_resume_test,
    "g76-waiting-index": run_g76_stop_while_waiting_for_index_test,
    "g76-tapered": run_tapered_g76_stop_resume_test,
    "g76-single-step": run_g76_single_step_test,
    "g76-tapered-single-step": run_tapered_g76_single_step_test,
    "g76-inflight-single-step": run_inflight_g76_single_step_test,
    "g76-exit-taper": run_cylindrical_g76_exit_taper_stop_test,
    "g76-tapered-exit-taper": run_tapered_g76_exit_taper_stop_test,
    "g76-handoff-stress": run_g76_cut_retract_handoff_stress_test,
    "rigid-tap": run_rigid_tap_stop_resume_test,
    "orientation": run_spindle_orientation_stop_test,
    "dwell": run_dwell_stop_resume_test,
    "multi-spindle": run_multi_spindle_stop_resume_test,
    "css": run_css_stop_resume_test,
}

scenario = os.environ.get("RESUMABLE_STOP_SCENARIO")
if scenario not in SCENARIOS:
    fail("unknown resumable-stop scenario: %s" % scenario)

SCENARIOS[scenario]()
print("resumable stop scenario ok: %s" % scenario)
sys.exit(0)
