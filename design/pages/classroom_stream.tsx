import { useState } from "react";
import { slot, type Mode } from "../slots.ts";
import { ClassroomHeader } from "../components/ClassroomHeader.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface AnnouncementItem {
  id: string;
  title: string;
  author: string;
  created_at: string;
  body_text: string;
  is_pinned: boolean;
}

export interface ClassroomStreamFixture {
  site_name: string;
  classroom_id: string;
  classroom_name: string;
  classroom_description: string;
  role_label: string;
  is_teacher: boolean;
  composer_heading: string;
  title_label: string;
  body_label: string;
  body_help: string;
  post_label: string;
  pinned_label: string;
  feed_heading: string;
  announcements: AnnouncementItem[];
}

export const classroomStreamFixture: Record<Locale, ClassroomStreamFixture> = {
  th: {
    site_name: "CMS Learn",
    classroom_id: "mwit-posn-2026",
    classroom_name: "POSN ค่าย 1 — ห้อง A (2569)",
    classroom_description: "พื้นฐานอัลกอริทึม ผลรวมสะสม การค้นหาแบบกว้าง และโจทย์จำลองสถานการณ์",
    role_label: "ผู้สอน",
    is_teacher: true,
    composer_heading: "เขียนประกาศใหม่",
    title_label: "หัวข้อประกาศ",
    body_label: "เนื้อหา",
    body_help: "รองรับข้อความธรรมดาหรือ HTML พื้นฐาน (ย่อหน้า รายการ ลิงก์) แท็กที่ไม่ปลอดภัยจะถูกปฏิเสธ",
    post_label: "โพสต์ประกาศ",
    pinned_label: "ปักหมุด",
    feed_heading: "ประกาศล่าสุด",
    announcements: [
      {
        id: "ann-1",
        title: "กำหนดการส่งชุดฝึกหัด Prefix Sum และ BFS",
        author: "อ.สมชาย",
        created_at: "2026-12-30 09:15 UTC",
        body_text: "กรุณาส่งโจทย์ Range Sum Query และ Shortest Path in a Grid ภายในวันอังคารที่ 5 ม.ค. 2570 เวลา 23:59 น. แนะนำให้ทดลองเคสขอบเขตก่อนส่งจริง",
        is_pinned: true,
      },
      {
        id: "ann-2",
        title: "แนวทางการตั้งชื่อไฟล์และใช้ I/O แบบเร็วใน C++",
        author: "อ.สุดา",
        created_at: "2026-12-27 14:30 UTC",
        body_text: "สำหรับข้อที่มี n, q สูงถึง 200,000 ให้ใช้ ios::sync_with_stdio(false); cin.tie(nullptr); และหลีกเลี่ยง endl ในลูปหลักเพื่อป้องกัน Time Limit Exceeded",
        is_pinned: false,
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    classroom_id: "mwit-posn-2026",
    classroom_name: "POSN Camp 1 — Section A (2026)",
    classroom_description: "Foundational algorithms, prefix sums, breadth-first search, and simulation drills.",
    role_label: "Teacher",
    is_teacher: true,
    composer_heading: "New announcement",
    title_label: "Announcement title",
    body_label: "Announcement body",
    body_help: "Plain text or simple HTML (paragraphs, lists, links). Unsafe HTML is rejected.",
    post_label: "Post announcement",
    pinned_label: "Pinned",
    feed_heading: "Stream feed",
    announcements: [
      {
        id: "ann-1",
        title: "Prefix Sum and BFS drill deadline",
        author: "Prof. Somchai",
        created_at: "2026-12-30 09:15 UTC",
        body_text: "Please complete Range Sum Query and Shortest Path in a Grid by Tuesday, Jan 5, 2027 at 23:59. Remember to test edge cases before final submission.",
        is_pinned: true,
      },
      {
        id: "ann-2",
        title: "Fast I/O reminder for C++ submissions",
        author: "Prof. Suda",
        created_at: "2026-12-27 14:30 UTC",
        body_text: "On tasks with n and q up to 200,000, add ios::sync_with_stdio(false); cin.tie(nullptr); and avoid endl inside tight output loops.",
        is_pinned: false,
      },
    ],
  },
};

export function ClassroomStream({ mode, data }: { mode: Mode; data: ClassroomStreamFixture }) {
  const [title, setTitle] = useState("");
  const [body, setBody] = useState("");
  const [posts, setPosts] = useState<AnnouncementItem[]>(data.announcements);
  const [notice, setNotice] = useState("");

  const handlePost = (event: React.FormEvent) => {
    event.preventDefault();
    if (title.trim() === "" || body.trim() === "") {
      return;
    }
    const created: AnnouncementItem = {
      id: "ann-local-" + String(posts.length + 1),
      title: title.trim(),
      author: data.role_label,
      created_at: "Preview just now",
      body_text: body.trim(),
      is_pinned: false,
    };
    setPosts([created, ...posts]);
    setTitle("");
    setBody("");
    setNotice(
      data.post_label === "Post announcement"
        ? "Preview only — live announcements POST to /classrooms/{id}/announcements."
        : "หน้าต่างออกแบบเท่านั้น — ระบบจริงส่งไปยัง /classrooms/{id}/announcements",
    );
  };

  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.classroom_name}
      body={
        <div className="page-shell">
          <ClassroomHeader
            mode={mode}
            classroom_id={data.classroom_id}
            classroom_name={data.classroom_name}
            role_label={data.role_label}
            active="stream"
            subtitle={data.classroom_description}
          />

          <div className="cls-stream-layout">
            <section className="cls-feed-col" aria-label={data.feed_heading}>
              {(mode === "design" ? posts : data.announcements).map((item) => (
                <article
                  key={item.id}
                  className={item.is_pinned ? "cls-post is-pinned" : "cls-post"}
                >
                  <div className="cls-post-head">
                    <h2>{item.title}</h2>
                    {item.is_pinned && (
                      <span is-="badge" cap-="round" className="verify-badge is-ok">
                        {slot(mode, "pinned_label", data.pinned_label)}
                      </span>
                    )}
                  </div>
                  <p className="cls-post-meta digits m-0">
                    {item.author} · {item.created_at}
                  </p>
                  <p className="cls-post-body m-0">{item.body_text}</p>
                </article>
              ))}
            </section>

            {data.is_teacher && (
              <aside className="cls-composer-col">
                <FluidBox label={slot(mode, "composer_heading", data.composer_heading)} staticBorder>
                  <form
                    className="cell-stack"
                    method="post"
                    action={"/classrooms/" + data.classroom_id + "/announcements"}
                    onSubmit={mode === "design" ? handlePost : undefined}
                  >
                    <label className="cell-input-row" htmlFor="announcement-title">
                      <span className="label-text">{slot(mode, "title_label", data.title_label)}</span>
                      <span className="prompt-line">
                        <span className="prompt-mark" aria-hidden="true">›</span>
                        <input
                          id="announcement-title"
                          name="title"
                          type="text"
                          required
                          value={mode === "design" ? title : undefined}
                          onChange={mode === "design" ? (event) => setTitle(event.target.value) : undefined}
                        />
                      </span>
                    </label>
                    <label className="grid gap-1" htmlFor="announcement-body">
                      <span className="label-text">{slot(mode, "body_label", data.body_label)}</span>
                      <textarea
                        id="announcement-body"
                        name="body"
                        className="task-stdin-textarea"
                        rows={6}
                        required
                        value={mode === "design" ? body : undefined}
                        onChange={mode === "design" ? (event) => setBody(event.target.value) : undefined}
                      />
                    </label>
                    <p className="m-0 text-muted">{slot(mode, "body_help", data.body_help)}</p>
                    {notice !== "" && <p className="auth-alert-line is-warn">{notice}</p>}
                    <button type="submit" className="tui-btn tui-btn-primary">
                      {slot(mode, "post_label", data.post_label)}
                    </button>
                  </form>
                </FluidBox>
              </aside>
            )}
          </div>
        </div>
      }
    />
  );
}
