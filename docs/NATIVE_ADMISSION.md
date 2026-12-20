# Native admission integration

Offline queue/native mutation acquires generic character and account-change admission and retains the tickets
through the independent database commit/readback. Pending relocation/apply work registers as persistence busy.
Original request readback precedes acquiring a new lease, so a retry still reports its original receipt while another
coordinator holds the actor. Existing player progression behavior is unchanged.

Verified in the paired native worldserver/unit_tests build and full 7190-pass suite (158 mandatory; 5479 skipped,
1 disabled). Changed translation unit passed a no-PCH check with Werror except 11 pre-existing
logical-op-parentheses warnings. Official AC codestyle passed. Live activation is a separate operation.
