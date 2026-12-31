start:
  %len = trunc i64 %arg_0_len to i32
  %from = trunc i64 %arg_1 to i32
  br label %next
next:
  %at = phi i32 [ %from, %start ], [ %after4, %four ], [ %after1, %one ], [ %after, %letter ]
  %more = icmp ult i32 %at, %len
  br i1 %more, label %look, label %good
look:
  %p = getelementptr i8, ptr %arg_0_ptr, i32 %at
  %left = sub i32 %len, %at
  %enough = icmp uge i32 %left, 4
  %address = ptrtoint ptr %p to i32
  %low = and i32 %address, 3
  %aligned = icmp eq i32 %low, 0
  %fast = and i1 %enough, %aligned
  br i1 %fast, label %word, label %byte
word:
  %w = load i32, ptr %p, align 4
  %high = and i32 %w, -2139062144
  %ascii4 = icmp eq i32 %high, 0
  br i1 %ascii4, label %four, label %byte
four:
  %after4 = add i32 %at, 4
  br label %next
byte:
  %b = load i8, ptr %p, align 1
  %ascii = icmp sge i8 %b, 0
  br i1 %ascii, label %one, label %other
one:
  %after1 = add i32 %at, 1
  br label %next
other:
  %at64 = zext i32 %at to i64
  %r = call fastcc { i64, i64 } STEP(ptr %arg_0_ptr, i64 %arg_0_len, i64 %at64, i8 %b)
  %tag = extractvalue { i64, i64 } %r, 0
  %tag8 = trunc i64 %tag to i8
  %fine = icmp eq i8 %tag8, 0
  br i1 %fine, label %letter, label %bad
letter:
  %size = extractvalue { i64, i64 } %r, 1
  %size32 = trunc i64 %size to i32
  %after = add i32 %at, %size32
  br label %next
bad:
  ret { i64, i64 } %r
good:
  ret { i64, i64 } zeroinitializer
