import { slot, type Mode } from "../slots.ts";
import { RepeatList } from "../repeat.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Button } from "../components/Button.tsx";
import { Layout } from "./layout.tsx";
import type { Locale } from "../locale.tsx";

export interface ClassroomIndexCard {
  id: string;
  name: string;
  description: string;
  role: "owner" | "teacher" | "learner" | "admin";
  role_label: string;
  member_count: number;
  active_assignments: number;
  next_due_label: string;
}

export interface ClassroomIndexFixture {
  site_name: string;
  heading: string;
  lede: string;
  open_label: string;
  assignments_link_label: string;
  members_label: string;
  assignments_label: string;
  due_label: string;
  empty_title: string;
  empty_message: string;
  classrooms: ClassroomIndexCard[];
}

export const classroomIndexFixture: Record<Locale, ClassroomIndexFixture> = {
  th: {
    site_name: "CMS Learn",
    heading: "ห้องเรียน",
    lede: "เข้าถึงประกาศ งานที่มอบหมาย รายชื่อสมาชิก และสมุดคะแนนสำหรับแต่ละห้อง",
    open_label: "เปิดห้องเรียน",
    assignments_link_label: "ดูงานทั้งหมด",
    members_label: "สมาชิก",
    assignments_label: "งาน",
    due_label: "กำหนดส่งถัดไป",
    empty_title: "ยังไม่มีห้องเรียน",
    empty_message: "เข้าร่วมห้องเรียนเพื่อดูบทเรียนและงานที่ได้รับมอบหมายที่นี่",
    classrooms: [
      {
        id: "mwit-posn-2026",
        name: "POSN ค่าย 1 — ห้อง A (2569)",
        description: "พื้นฐานอัลกอริทึม ผลรวมสะสม การค้นหาแบบกว้าง และโจทย์จำลองสถานการณ์",
        role: "teacher",
        role_label: "ผู้สอน",
        member_count: 34,
        active_assignments: 3,
        next_due_label: "2027-01-05 23:59",
      },
      {
        id: "toi-camp2-graphs",
        name: "TOI ค่าย 2 — กราฟและ DP",
        description: "เตรียมความพร้อมสู่ระดับโอลิมปิกวิชาการ เน้นกราฟถ่วงน้ำหนักและการโปรแกรมพลวัต",
        role: "owner",
        role_label: "เจ้าของห้อง",
        member_count: 22,
        active_assignments: 2,
        next_due_label: "2027-01-12 20:00",
      },
      {
        id: "intro-cpp-m4",
        name: "การเขียนโปรแกรม C++ ม.4",
        description: "การรับส่งข้อมูล เงื่อนไข ลูป และอาร์เรย์สำหรับผู้เริ่มต้น",
        role: "learner",
        role_label: "ผู้เรียน",
        member_count: 38,
        active_assignments: 1,
        next_due_label: "2027-01-03 18:00",
      },
    ],
  },
  en: {
    site_name: "CMS Learn",
    heading: "Classrooms",
    lede: "Open announcements, assignments, rosters, and gradebooks for each group you belong to.",
    open_label: "Open classroom",
    assignments_link_label: "Assignments",
    members_label: "Members",
    assignments_label: "Active",
    due_label: "Next due",
    empty_title: "No classrooms yet",
    empty_message: "Join a classroom to see lessons and assignments here.",
    classrooms: [
      {
        id: "mwit-posn-2026",
        name: "POSN Camp 1 — Section A (2026)",
        description: "Foundational algorithms, prefix sums, breadth-first search, and simulation drills.",
        role: "teacher",
        role_label: "Teacher",
        member_count: 34,
        active_assignments: 3,
        next_due_label: "2027-01-05 23:59",
      },
      {
        id: "toi-camp2-graphs",
        name: "TOI Camp 2 — Graphs & DP",
        description: "Olympiad preparation focusing on weighted graphs and dynamic programming transitions.",
        role: "owner",
        role_label: "Owner",
        member_count: 22,
        active_assignments: 2,
        next_due_label: "2027-01-12 20:00",
      },
      {
        id: "intro-cpp-m4",
        name: "Introductory C++ (Grade 10)",
        description: "Standard input and output, branching, loops, and arrays for first-year learners.",
        role: "learner",
        role_label: "Learner",
        member_count: 38,
        active_assignments: 1,
        next_due_label: "2027-01-03 18:00",
      },
    ],
  },
};

const placeholderClassroom: ClassroomIndexCard = {
  id: "c",
  name: "",
  description: "",
  role: "learner",
  role_label: "",
  member_count: 0,
  active_assignments: 0,
  next_due_label: "",
};

export function ClassroomIndex({ mode, data }: { mode: Mode; data: ClassroomIndexFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.heading}
      body={
        <div className="page-shell">
          <div className="page-head">
            <h1>{slot(mode, "heading", data.heading)}</h1>
            <p>{slot(mode, "lede", data.lede)}</p>
          </div>

          <RepeatList
            mode={mode}
            tag="div"
            className="cls-card-grid"
            alias="classroom"
            collection="classrooms"
            items={data.classrooms}
            placeholder={placeholderClassroom}
          >
            {(classroom) => (
              <FluidBox label={slot(mode, "classroom.role_label", classroom.role_label)} staticBorder className="cls-card">
                <div className="cls-card-inner">
                  <div className="cls-card-top">
                    <h2 className="cls-card-title">{slot(mode, "classroom.name", classroom.name)}</h2>
                    <p className="m-0 text-muted">{slot(mode, "classroom.description", classroom.description)}</p>
                  </div>

                  <dl className="cls-card-stats digits">
                    <div>
                      <dt>{slot(mode, "members_label", data.members_label)}</dt>
                      <dd>{slot(mode, "classroom.member_count", String(classroom.member_count))}</dd>
                    </div>
                    <div>
                      <dt>{slot(mode, "assignments_label", data.assignments_label)}</dt>
                      <dd>{slot(mode, "classroom.active_assignments", String(classroom.active_assignments))}</dd>
                    </div>
                    <div>
                      <dt>{slot(mode, "due_label", data.due_label)}</dt>
                      <dd>{slot(mode, "classroom.next_due_label", classroom.next_due_label)}</dd>
                    </div>
                  </dl>

                  <div className="cls-card-actions">
                    <Button
                      variant="primary"
                      size="sm"
                      href={"/classrooms/" + slot(mode, "classroom.id", classroom.id) + "/stream"}
                    >
                      {slot(mode, "open_label", data.open_label)}
                    </Button>
                    <Button
                      variant="ghost"
                      size="sm"
                      href={"/classrooms/" + slot(mode, "classroom.id", classroom.id) + "/assignments"}
                    >
                      {slot(mode, "assignments_link_label", data.assignments_link_label)} →
                    </Button>
                  </div>
                </div>
              </FluidBox>
            )}
          </RepeatList>
        </div>
      }
    />
  );
}
